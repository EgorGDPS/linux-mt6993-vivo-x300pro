// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vivo X300 Pro (PD2502 / MT6993) SGM37864 Rear Flashlight / Torch LED Driver
 * I2C9 (0x139d0000, clk wrap 0x13a50000, SCL9=GPIO 200, SDA9=GPIO 201) @ 0x63
 * Registers /sys/class/leds/white:torch for Phosh quick-settings integration.
 */

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>

#define DRV_NAME		"sgm37864-torch"

#define GPIO_BASE_PHYS		0x1002d000ULL
#define GPIO_BASE_SIZE		0x1000U
#define IIC_WRAP_E_PHYS		0x13a50000ULL
#define IIC_WRAP_E_SIZE		0x1000U
#define I2C9_BASE_PHYS		0x139d0000ULL
#define I2C9_BASE_SIZE		0x1000U

#define SGM37864_I2C_ADDR	0x63
#define SGM37864_REG_ENABLE	0x01
#define SGM37864_REG_TORCH_LED1	0x05
#define SGM37864_REG_TORCH_LED2	0x06
#define SGM37864_REG_TIMING	0x08
#define SGM37864_REG_DEVID	0x0c

#define SGM37864_MODE_MASK	0x0f	/* mode[3:2] | led2[1] | led1[0] */
#define SGM37864_TORCH_ON	0x0b	/* torch mode (0x08) | LED1 | LED2 */
#define SGM37864_MAX_BRIGHTNESS	64	/* safe continuous torch cap (of 127) */

struct sgm37864_torch {
	struct led_classdev cdev;
	void __iomem *gpio;
	void __iomem *iic_wrap;
	void __iomem *i2c9;
	struct mutex lock;
};

static struct platform_device *sgm_pdev;

static void mt6993_gpio_set_mode(struct sgm37864_torch *s, u32 pin, u32 mode)
{
	u32 reg = 0x300 + (pin / 4) * 0x10;
	u32 sh = (pin % 4) * 8;

	writel(0x1fU << sh, s->gpio + reg + 8);
	if (mode)
		writel((mode & 0x1fU) << sh, s->gpio + reg + 4);
}

static void mt6993_i2c9_init_hw(struct sgm37864_torch *s)
{
	writel(0x1f, s->iic_wrap + 0xe04);
	mt6993_gpio_set_mode(s, 200, 1); /* SCL9 */
	mt6993_gpio_set_mode(s, 201, 1); /* SDA9 */
}

static int mt6993_i2c9_xfer(struct sgm37864_torch *s, bool read, u8 *buf, int len)
{
	int i, timeout;
	u32 st = 0;

	writel(1, s->i2c9 + 0x50);
	udelay(50);
	writel(1, s->i2c9 + 0x38);
	writel(0x3ff, s->i2c9 + 0x0c);
	writel(0x0001, s->i2c9 + 0x48);
	writel(0x0520, s->i2c9 + 0x20);
	writel(0x0520, s->i2c9 + 0x2c);
	writel(0x0003, s->i2c9 + 0x34);
	writel((SGM37864_I2C_ADDR << 1) | (read ? 1 : 0), s->i2c9 + 0x94);
	writel(0x0020, s->i2c9 + 0x10);
	writel(len, s->i2c9 + 0x14);
	writel(1, s->i2c9 + 0x18);

	if (!read) {
		for (i = 0; i < len; i++)
			writeb(buf[i], s->i2c9 + 0x00);
	}

	writel(1, s->i2c9 + 0x24);
	for (timeout = 0; timeout < 2000; timeout++) {
		st = readl(s->i2c9 + 0x0c);
		if (st)
			break;
		udelay(20);
	}

	if (read && st == 1) {
		for (i = 0; i < len; i++)
			buf[i] = readb(s->i2c9 + 0x00);
	}
	writel(st, s->i2c9 + 0x0c);
	return (st == 1) ? 0 : -EIO;
}

static int sgm_read8(struct sgm37864_torch *s, u8 reg, u8 *val)
{
	int ret = mt6993_i2c9_xfer(s, false, &reg, 1);

	if (ret)
		return ret;
	return mt6993_i2c9_xfer(s, true, val, 1);
}

static int sgm_write8(struct sgm37864_torch *s, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };

	return mt6993_i2c9_xfer(s, false, buf, 2);
}

static int sgm37864_set_brightness(struct led_classdev *cdev,
				   enum led_brightness value)
{
	struct sgm37864_torch *s = container_of(cdev, struct sgm37864_torch, cdev);
	unsigned int val = min_t(unsigned int, value, SGM37864_MAX_BRIGHTNESS);
	u8 en = 0x80;
	int ret;

	mutex_lock(&s->lock);
	mt6993_i2c9_init_hw(s);

	sgm_read8(s, SGM37864_REG_ENABLE, &en);
	en &= ~SGM37864_MODE_MASK;

	if (val == 0) {
		ret = sgm_write8(s, SGM37864_REG_ENABLE, en);
		mutex_unlock(&s->lock);
		return ret;
	}

	ret = sgm_write8(s, SGM37864_REG_TORCH_LED1, (u8)val);
	if (!ret)
		ret = sgm_write8(s, SGM37864_REG_TORCH_LED2, (u8)val);
	if (!ret)
		ret = sgm_write8(s, SGM37864_REG_ENABLE, en | SGM37864_TORCH_ON);

	mutex_unlock(&s->lock);
	return ret;
}

static int sgm37864_probe(struct platform_device *pdev)
{
	struct sgm37864_torch *s;
	u8 devid = 0, en = 0x80, timing = 0;
	int ret;

	s = devm_kzalloc(&pdev->dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;

	mutex_init(&s->lock);
	platform_set_drvdata(pdev, s);

	s->gpio = devm_ioremap(&pdev->dev, GPIO_BASE_PHYS, GPIO_BASE_SIZE);
	s->iic_wrap = devm_ioremap(&pdev->dev, IIC_WRAP_E_PHYS, IIC_WRAP_E_SIZE);
	s->i2c9 = devm_ioremap(&pdev->dev, I2C9_BASE_PHYS, I2C9_BASE_SIZE);
	if (!s->gpio || !s->iic_wrap || !s->i2c9)
		return -ENOMEM;

	mt6993_i2c9_init_hw(s);

	ret = sgm_read8(s, SGM37864_REG_DEVID, &devid);
	if (ret) {
		dev_err(&pdev->dev, "SGM37864 @ 0x63 not responding: %d\n", ret);
		return -ENODEV;
	}

	/* Ensure safe default timing and start OFF */
	if (!sgm_read8(s, SGM37864_REG_TIMING, &timing) && timing == 0)
		sgm_write8(s, SGM37864_REG_TIMING, 0x07);
	if (!sgm_read8(s, SGM37864_REG_ENABLE, &en))
		sgm_write8(s, SGM37864_REG_ENABLE, en & ~SGM37864_MODE_MASK);

	s->cdev.name = "white:torch";
	s->cdev.max_brightness = SGM37864_MAX_BRIGHTNESS;
	s->cdev.brightness_set_blocking = sgm37864_set_brightness;

	ret = devm_led_classdev_register(&pdev->dev, &s->cdev);
	if (ret) {
		dev_err(&pdev->dev, "devm_led_classdev_register failed: %d\n", ret);
		return ret;
	}

	dev_info(&pdev->dev, "SGM37864 torch registered as /sys/class/leds/white:torch (devid=0x%02x)\n",
		 devid);
	return 0;
}

static void sgm37864_remove(struct platform_device *pdev)
{
	struct sgm37864_torch *s = platform_get_drvdata(pdev);
	u8 en = 0x80;

	mutex_lock(&s->lock);
	mt6993_i2c9_init_hw(s);
	if (!sgm_read8(s, SGM37864_REG_ENABLE, &en))
		sgm_write8(s, SGM37864_REG_ENABLE, en & ~SGM37864_MODE_MASK);
	mutex_unlock(&s->lock);
}

static struct platform_driver sgm37864_driver = {
	.probe = sgm37864_probe,
	.remove = sgm37864_remove,
	.driver = {
		.name = DRV_NAME,
	},
};

static int __init sgm37864_init(void)
{
	int ret = platform_driver_register(&sgm37864_driver);

	if (ret)
		return ret;

	sgm_pdev = platform_device_register_simple(DRV_NAME, -1, NULL, 0);
	if (IS_ERR(sgm_pdev)) {
		ret = PTR_ERR(sgm_pdev);
		platform_driver_unregister(&sgm37864_driver);
		return ret;
	}
	return 0;
}

static void __exit sgm37864_exit(void)
{
	platform_device_unregister(sgm_pdev);
	platform_driver_unregister(&sgm37864_driver);
}

module_init(sgm37864_init);
module_exit(sgm37864_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Vivo X300 Pro SGM37864 Rear Flashlight / Torch LED Driver");
