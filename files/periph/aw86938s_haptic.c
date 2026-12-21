// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vivo X300 Pro (PD2502 / MT6993) AW86938S Linear Haptic Motor Driver
 * I2C3 (0x12970000, SCL3=GPIO 70, SDA3=GPIO 71, reset=GPIO 141) @ 0x5a
 * Exposes standard Linux input FF_RUMBLE device for Phosh feedbackd.
 */

#include <linux/delay.h>
#include <linux/input.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

#define DRV_NAME		"aw86938s-haptic"

#define GPIO_BASE_PHYS		0x1002d000ULL
#define GPIO_BASE_SIZE		0x1000U
#define IIC_WRAP_S_PHYS		0x129d0000ULL
#define IIC_WRAP_S_SIZE		0x1000U
#define I2C3_BASE_PHYS		0x12970000ULL
#define I2C3_BASE_SIZE		0x1000U

#define AW86938S_I2C_ADDR	0x5a
#define AW86938S_REG_PLAYCFG2	0x07	/* GAIN */
#define AW86938S_REG_PLAYCFG3	0x08	/* PLAY_MODE[1:0] | BRK_EN[2] */
#define AW86938S_REG_PLAYCFG4	0x09	/* 0x01=GO, 0x02=STOP */
#define AW86938S_REG_CONTCFG6	0x1d	/* DRV1_LVL */
#define AW86938S_REG_CONTCFG7	0x1e	/* DRV2_LVL */
#define AW86938S_REG_CONTCFG9	0x20	/* DRV1_TIME */
#define AW86938S_REG_CONTCFG10	0x21	/* DRV2_TIME */
#define AW86938S_REG_CHIPIDH	0x64
#define AW86938S_REG_CHIPIDL	0x65

struct aw_haptic {
	struct platform_device *pdev;
	struct input_dev *input;
	void __iomem *gpio;
	void __iomem *iic_wrap;
	void __iomem *i2c3;

	struct mutex lock;
	struct work_struct work;
	u16 pending_mag;
	bool active;
};

static struct platform_device *aw_haptic_pdev;

static void mt6993_gpio_set_mode(struct aw_haptic *h, u32 pin, u32 mode)
{
	u32 reg = 0x300 + (pin / 4) * 0x10;
	u32 sh = (pin % 4) * 8;

	writel(0x1fU << sh, h->gpio + reg + 8);
	if (mode)
		writel((mode & 0x1fU) << sh, h->gpio + reg + 4);
}

static void mt6993_gpio_set_out(struct aw_haptic *h, u32 pin, int val)
{
	u32 dir_reg = (pin / 32) * 0x10;
	u32 dout_reg = 0x100 + (pin / 32) * 0x10;
	u32 bit = BIT(pin % 32);

	mt6993_gpio_set_mode(h, pin, 0);
	writel(bit, h->gpio + dir_reg + 4);
	writel(bit, h->gpio + dout_reg + (val ? 4 : 8));
}

static void mt6993_i2c3_init_hw(struct aw_haptic *h)
{
	writel(0x1f, h->iic_wrap + 0xe04);
	mt6993_gpio_set_mode(h, 70, 1); /* SCL3 */
	mt6993_gpio_set_mode(h, 71, 1); /* SDA3 */
}

static int mt6993_i2c3_xfer(struct aw_haptic *h, bool read, u8 *buf, int len)
{
	int i, timeout;
	u32 st = 0;

	writel(1, h->i2c3 + 0x50);
	udelay(50);
	writel(1, h->i2c3 + 0x38);
	writel(0x3ff, h->i2c3 + 0x0c);
	writel(0x0001, h->i2c3 + 0x48);
	writel(0x0520, h->i2c3 + 0x20);
	writel(0x0520, h->i2c3 + 0x2c);
	writel(0x0003, h->i2c3 + 0x34);
	writel((AW86938S_I2C_ADDR << 1) | (read ? 1 : 0), h->i2c3 + 0x94);
	writel(0x0020, h->i2c3 + 0x10);
	writel(len, h->i2c3 + 0x14);
	writel(1, h->i2c3 + 0x18);

	if (!read) {
		for (i = 0; i < len; i++)
			writeb(buf[i], h->i2c3 + 0x00);
	}

	writel(1, h->i2c3 + 0x24);
	for (timeout = 0; timeout < 2000; timeout++) {
		st = readl(h->i2c3 + 0x0c);
		if (st)
			break;
		udelay(20);
	}

	if (read && st == 1) {
		for (i = 0; i < len; i++)
			buf[i] = readb(h->i2c3 + 0x00);
	}
	writel(st, h->i2c3 + 0x0c);
	return (st == 1) ? 0 : -EIO;
}

static int aw_read8(struct aw_haptic *h, u8 reg, u8 *val)
{
	int ret = mt6993_i2c3_xfer(h, false, &reg, 1);

	if (ret)
		return ret;
	return mt6993_i2c3_xfer(h, true, val, 1);
}

static int aw_write8(struct aw_haptic *h, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };

	return mt6993_i2c3_xfer(h, false, buf, 2);
}

static void aw_haptic_work(struct work_struct *work)
{
	struct aw_haptic *h = container_of(work, struct aw_haptic, work);
	u16 mag;
	u8 reg08 = 0;

	mutex_lock(&h->lock);
	mag = READ_ONCE(h->pending_mag);
	mt6993_i2c3_init_hw(h);

	if (mag == 0) {
		if (h->active) {
			aw_write8(h, AW86938S_REG_PLAYCFG4, 0x02); /* STOP */
			h->active = false;
		}
		mutex_unlock(&h->lock);
		return;
	}

	/* Scale FF magnitude (1..65535) to safe LRA drive level (0x24..0x60) */
	{
		u8 lvl = 0x24 + (u8)(((u32)mag * (0x60 - 0x24)) / 65535U);

		aw_write8(h, AW86938S_REG_PLAYCFG2, 0x80);
		if (!aw_read8(h, AW86938S_REG_PLAYCFG3, &reg08))
			aw_write8(h, AW86938S_REG_PLAYCFG3, (reg08 & ~0x07) | 0x06);
		else
			aw_write8(h, AW86938S_REG_PLAYCFG3, 0x16);
		aw_write8(h, AW86938S_REG_CONTCFG6, lvl);
		aw_write8(h, AW86938S_REG_CONTCFG7, lvl);
		aw_write8(h, AW86938S_REG_CONTCFG9, 0xff);
		aw_write8(h, AW86938S_REG_CONTCFG10, 0xff);
		aw_write8(h, AW86938S_REG_PLAYCFG4, 0x01); /* GO */
		h->active = true;
	}
	mutex_unlock(&h->lock);
}

static int aw_haptic_play(struct input_dev *dev, void *data, struct ff_effect *effect)
{
	struct aw_haptic *h = input_get_drvdata(dev);
	u16 mag = max(effect->u.rumble.strong_magnitude,
		      effect->u.rumble.weak_magnitude);

	WRITE_ONCE(h->pending_mag, mag);
	schedule_work(&h->work);
	return 0;
}

static int aw_haptic_probe(struct platform_device *pdev)
{
	struct aw_haptic *h;
	u8 idh = 0, idl = 0;
	int ret;

	h = devm_kzalloc(&pdev->dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;

	h->pdev = pdev;
	mutex_init(&h->lock);
	INIT_WORK(&h->work, aw_haptic_work);
	platform_set_drvdata(pdev, h);

	h->gpio = devm_ioremap(&pdev->dev, GPIO_BASE_PHYS, GPIO_BASE_SIZE);
	h->iic_wrap = devm_ioremap(&pdev->dev, IIC_WRAP_S_PHYS, IIC_WRAP_S_SIZE);
	h->i2c3 = devm_ioremap(&pdev->dev, I2C3_BASE_PHYS, I2C3_BASE_SIZE);
	if (!h->gpio || !h->iic_wrap || !h->i2c3)
		return -ENOMEM;

	mt6993_i2c3_init_hw(h);
	mt6993_gpio_set_out(h, 141, 1); /* Release AW86938S reset */
	msleep(5);

	ret = aw_read8(h, AW86938S_REG_CHIPIDH, &idh);
	if (!ret)
		ret = aw_read8(h, AW86938S_REG_CHIPIDL, &idl);
	if (ret) {
		dev_err(&pdev->dev, "AW86938S @ 0x5a not responding: %d\n", ret);
		return -ENODEV;
	}

	/* Ensure motor is stopped initially */
	aw_write8(h, AW86938S_REG_PLAYCFG4, 0x02);

	h->input = devm_input_allocate_device(&pdev->dev);
	if (!h->input)
		return -ENOMEM;

	h->input->name = "Vivo X300 Pro Haptic Motor";
	h->input->id.bustype = BUS_I2C;
	h->input->dev.parent = &pdev->dev;
	input_set_drvdata(h->input, h);
	input_set_capability(h->input, EV_FF, FF_RUMBLE);

	ret = input_ff_create_memless(h->input, NULL, aw_haptic_play);
	if (ret) {
		dev_err(&pdev->dev, "input_ff_create_memless failed: %d\n", ret);
		return ret;
	}

	ret = input_register_device(h->input);
	if (ret)
		return ret;

	dev_info(&pdev->dev, "AW86938S haptic motor registered (chip_id=0x%02x%02x)\n",
		 idh, idl);
	return 0;
}

static void aw_haptic_remove(struct platform_device *pdev)
{
	struct aw_haptic *h = platform_get_drvdata(pdev);

	cancel_work_sync(&h->work);
	mutex_lock(&h->lock);
	mt6993_i2c3_init_hw(h);
	aw_write8(h, AW86938S_REG_PLAYCFG4, 0x02);
	mutex_unlock(&h->lock);
}

static struct platform_driver aw_haptic_driver = {
	.probe = aw_haptic_probe,
	.remove = aw_haptic_remove,
	.driver = {
		.name = DRV_NAME,
	},
};

static int __init aw_haptic_init(void)
{
	int ret;

	ret = platform_driver_register(&aw_haptic_driver);
	if (ret)
		return ret;

	aw_haptic_pdev = platform_device_register_simple(DRV_NAME, -1, NULL, 0);
	if (IS_ERR(aw_haptic_pdev)) {
		ret = PTR_ERR(aw_haptic_pdev);
		platform_driver_unregister(&aw_haptic_driver);
		return ret;
	}
	return 0;
}

static void __exit aw_haptic_exit(void)
{
	platform_device_unregister(aw_haptic_pdev);
	platform_driver_unregister(&aw_haptic_driver);
}

module_init(aw_haptic_init);
module_exit(aw_haptic_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Vivo X300 Pro AW86938S Linear Haptic Motor Driver");
