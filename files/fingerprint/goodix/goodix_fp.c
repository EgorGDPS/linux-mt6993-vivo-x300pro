// SPDX-License-Identifier: GPL-2.0
/*
 * Goodix ultrasonic fingerprint sensor (GUW5228/GUM5328), vivo PD2502.
 *
 * The TEE talks to the sensor over SPI7. Linux only provides the pins, the
 * SPI clock and the reset line, through the ioctls Goodix's library expects.
 * The 1.8 V rail is shared with the display panel, which keeps it on.
 */
#include <linux/clk.h>
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/of.h>
#include <linux/of_clk.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/uaccess.h>
#include <net/net_namespace.h>
#include <net/netlink.h>
#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#define GF_IOC_INIT		_IOR('g', 0, u8)
#define GF_IOC_EXIT		_IO('g', 1)
#define GF_IOC_RESET		_IO('g', 2)
#define GF_IOC_ENABLE_IRQ	_IO('g', 3)
#define GF_IOC_DISABLE_IRQ	_IO('g', 4)
#define GF_IOC_ENABLE_SPI_CLK	_IOW('g', 5, u32)
#define GF_IOC_DISABLE_SPI_CLK	_IO('g', 6)
#define GF_IOC_ENABLE_POWER	_IO('g', 7)
#define GF_IOC_DISABLE_POWER	_IO('g', 8)
#define GF_IOC_REMOVE		_IO('g', 12)
#define GF_IOC_SCREEN_MODE	_IOW('g', 15, u32)
#define GF_IOC_WAKELOCK		_IOW('g', 16, u32)
#define GF_IOC_REQUEST_RESOURCE	_IO('g', 100)
#define GF_IOC_RELEASE_RESOURCE	_IO('g', 101)

/* Goodix's library takes the netlink protocol number from GF_IOC_INIT */
#define GF_NETLINK		30
#define GF_NL_PAYLOAD		32
#define GF_NET_EVENT_IRQ	1

/*
 * SPI7 pins 84-87, function 2. The mainline pin table only lists the GPIO
 * function for them, so set the mode field here: 5 bits per pin, 4 pins per
 * register 8 bits apart, with separate set (+4) and clear (+8) registers.
 */
#define GPIO_BASE	0x1002d000
#define GPIO_MODE(pin)	(0x300 + (pin) / 4 * 0x10)

static void gf_pins(unsigned int func)
{
	void __iomem *base = ioremap(GPIO_BASE, 0x1000);
	unsigned int pin;

	if (!base)
		return;
	for (pin = 84; pin <= 87; pin++) {
		u32 shift = pin % 4 * 8;

		writel(0x1f << shift, base + GPIO_MODE(pin) + 8);
		writel(func << shift, base + GPIO_MODE(pin) + 4);
	}
	pr_info("goodix_fp: pin mode register %#x\n", readl(base + GPIO_MODE(84)));
	iounmap(base);
}

/*
 * The sensor signals with 0.3 ms pulses. The bootloader may leave the hardware
 * debounce of GPIO7 on, which swallows them: interrupt block "eint-s", input 3.
 */
static void gf_no_debounce(void)
{
	void __iomem *base = ioremap(0x12880000, 0x1000);

	if (!base)
		return;
	pr_info("goodix_fp: debounce register %#x\n", readl(base + 0x500));
	writel(0xffU << 24, base + 0x700);
	pr_info("goodix_fp: debounce register now %#x\n", readl(base + 0x500));
	iounmap(base);
}

static struct gpiod_lookup_table gf_gpios = {
	.dev_id = "goodix_fp",
	.table = {
		GPIO_LOOKUP("pinctrl_paris", 5, "reset", GPIO_ACTIVE_LOW),
		GPIO_LOOKUP("pinctrl_paris", 7, "irq", GPIO_ACTIVE_HIGH),
		{ }
	},
};

static bool trace;
module_param(trace, bool, 0644);
MODULE_PARM_DESC(trace, "log every request and interrupt");

static struct platform_device *gf_pdev;
static struct gpio_desc *gf_reset;
static struct clk *gf_clk;
static bool gf_clk_on;
static struct gpio_desc *gf_irq_gpio;
static int gf_irq;
static bool gf_irq_on;
static struct sock *gf_nl;
static u32 gf_portid;
static DEFINE_MUTEX(gf_lock);

static int gf_set_clk(bool on)
{
	int ret = 0;

	if (on && !gf_clk_on)
		ret = clk_prepare_enable(gf_clk);
	else if (!on && gf_clk_on)
		clk_disable_unprepare(gf_clk);
	if (!ret)
		gf_clk_on = on;
	return ret;
}

static void gf_send(u8 event)
{
	struct sk_buff *skb;
	struct nlmsghdr *nlh;
	u32 portid = READ_ONCE(gf_portid);

	if (!portid)
		return;
	skb = nlmsg_new(GF_NL_PAYLOAD, GFP_KERNEL);
	if (!skb)
		return;
	nlh = nlmsg_put(skb, 0, 0, 0, GF_NL_PAYLOAD, 0);
	memset(nlmsg_data(nlh), 0, GF_NL_PAYLOAD);
	*(u8 *)nlmsg_data(nlh) = event;
	netlink_unicast(gf_nl, skb, portid, MSG_DONTWAIT);
}

/* The library says hello once, which tells us where to send events */
static void gf_nl_input(struct sk_buff *skb)
{
	if (skb->len < NLMSG_HDRLEN || !netlink_capable(skb, CAP_SYS_ADMIN))
		return;
	WRITE_ONCE(gf_portid, NETLINK_CB(skb).portid);
}

static irqreturn_t gf_irq_thread(int irq, void *data)
{
	if (trace)
		dev_info(&gf_pdev->dev, "interrupt\n");
	pm_wakeup_event(&gf_pdev->dev, 500);
	gf_send(GF_NET_EVENT_IRQ);
	return IRQ_HANDLED;
}

static void gf_set_irq(bool on)
{
	if (on && !gf_irq_on)
		enable_irq(gf_irq);
	else if (!on && gf_irq_on)
		disable_irq(gf_irq);
	gf_irq_on = on;
}

static long gf_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	long ret = 0;

	mutex_lock(&gf_lock);
	if (trace)
		dev_info(&gf_pdev->dev, "ioctl %u, irq was %s\n", _IOC_NR(cmd), gf_irq_on ? "on" : "off");
	switch (cmd) {
	case GF_IOC_INIT:
		ret = put_user((u8)GF_NETLINK, (u8 __user *)arg);
		break;
	case GF_IOC_ENABLE_IRQ:
		gf_set_irq(true);
		break;
	case GF_IOC_DISABLE_IRQ:
	case GF_IOC_EXIT:
		gf_set_irq(false);
		break;
	case GF_IOC_REMOVE:
	case GF_IOC_SCREEN_MODE:
	case GF_IOC_WAKELOCK:
	case GF_IOC_REQUEST_RESOURCE:
	case GF_IOC_RELEASE_RESOURCE:
	case GF_IOC_ENABLE_POWER:
	case GF_IOC_DISABLE_POWER:
		break;
	case GF_IOC_RESET:
		gpiod_set_value_cansleep(gf_reset, 1);
		msleep(10);
		gpiod_set_value_cansleep(gf_reset, 0);
		msleep(20);
		break;
	case GF_IOC_ENABLE_SPI_CLK:
		ret = gf_set_clk(true);
		break;
	case GF_IOC_DISABLE_SPI_CLK:
		ret = gf_set_clk(false);
		break;
	default:
		dev_info(&gf_pdev->dev, "unhandled ioctl %#x\n", cmd);
		ret = -ENOTTY;
	}
	mutex_unlock(&gf_lock);
	return ret;
}

static int gf_release(struct inode *inode, struct file *f)
{
	mutex_lock(&gf_lock);
	gf_set_clk(false);
	gf_set_irq(false);
	WRITE_ONCE(gf_portid, 0);
	mutex_unlock(&gf_lock);
	return 0;
}

static const struct file_operations gf_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = gf_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.release = gf_release,
};

static struct miscdevice gf_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "goodix_fp",
	.fops = &gf_fops,
	.mode = 0600,
};

static int __init gf_init(void)
{
	struct netlink_kernel_cfg cfg = { .input = gf_nl_input };
	struct of_phandle_args args = { .args_count = 1 };
	int ret;

	gpiod_add_lookup_table(&gf_gpios);

	gf_pdev = platform_device_register_simple("goodix_fp", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(gf_pdev)) {
		ret = PTR_ERR(gf_pdev);
		goto err_maps;
	}

	args.np = of_find_compatible_node(NULL, NULL, "mediatek,mt6993-pericfg_ao");
	args.args[0] = CLK_PERAO_U_SPI7_BCLK_SPI;
	gf_clk = of_clk_get_from_provider(&args);
	of_node_put(args.np);
	if (IS_ERR(gf_clk)) {
		ret = PTR_ERR(gf_clk);
		goto err_pdev;
	}

	gf_reset = gpiod_get(&gf_pdev->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(gf_reset)) {
		ret = PTR_ERR(gf_reset);
		goto err_clk;
	}

	gf_irq_gpio = gpiod_get(&gf_pdev->dev, "irq", GPIOD_IN);
	if (IS_ERR(gf_irq_gpio)) {
		ret = PTR_ERR(gf_irq_gpio);
		goto err_gpio;
	}
	gf_nl = netlink_kernel_create(&init_net, GF_NETLINK, &cfg);
	if (!gf_nl) {
		ret = -ENOMEM;
		goto err_irq_gpio;
	}
	gf_irq = gpiod_to_irq(gf_irq_gpio);
	gf_no_debounce();
	ret = request_threaded_irq(gf_irq, NULL, gf_irq_thread,
				   IRQF_TRIGGER_RISING | IRQF_ONESHOT | IRQF_NO_AUTOEN,
				   "goodix_fp", &gf_misc);
	if (ret)
		goto err_nl;
	device_init_wakeup(&gf_pdev->dev, true);

	gf_pins(2);

	ret = misc_register(&gf_misc);
	if (ret)
		goto err_irq;
	dev_info(&gf_pdev->dev, "ready, SPI clock %lu Hz\n", clk_get_rate(gf_clk));
	return 0;

err_irq:
	gf_pins(0);
	free_irq(gf_irq, &gf_misc);
err_nl:
	netlink_kernel_release(gf_nl);
err_irq_gpio:
	gpiod_put(gf_irq_gpio);
err_gpio:
	gpiod_put(gf_reset);
err_clk:
	clk_put(gf_clk);
err_pdev:
	platform_device_unregister(gf_pdev);
err_maps:
	gpiod_remove_lookup_table(&gf_gpios);
	pr_err("goodix_fp: init failed: %d\n", ret);
	return ret;
}
module_init(gf_init);

static void __exit gf_exit(void)
{
	misc_deregister(&gf_misc);
	free_irq(gf_irq, &gf_misc);
	netlink_kernel_release(gf_nl);
	gf_set_clk(false);
	gf_pins(0);
	gpiod_put(gf_irq_gpio);
	gpiod_put(gf_reset);
	clk_put(gf_clk);
	platform_device_unregister(gf_pdev);
	gpiod_remove_lookup_table(&gf_gpios);
}
module_exit(gf_exit);

MODULE_DESCRIPTION("Goodix ultrasonic fingerprint sensor glue for vivo PD2502");
MODULE_LICENSE("GPL");
