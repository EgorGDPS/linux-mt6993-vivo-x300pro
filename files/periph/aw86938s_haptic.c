// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vivo X300 Pro (PD2502 / MT6993) AW86938S Linear Haptic Motor Driver
 * I2C client at 0x5a. It shares its bus with the NFC controller.
 * Exposes standard Linux input FF_RUMBLE device for Phosh feedbackd.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>

#define DRV_NAME		"aw86938s-haptic"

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
	struct i2c_client *client;
	struct input_dev *input;

	struct mutex lock;
	struct work_struct work;
	u16 pending_mag;
	bool active;
};

static int aw_read8(struct aw_haptic *h, u8 reg, u8 *val)
{
	int ret = i2c_smbus_read_byte_data(h->client, reg);

	if (ret < 0)
		return ret;
	*val = ret;
	return 0;
}

static int aw_write8(struct aw_haptic *h, u8 reg, u8 val)
{
	return i2c_smbus_write_byte_data(h->client, reg, val);
}

static void aw_haptic_work(struct work_struct *work)
{
	struct aw_haptic *h = container_of(work, struct aw_haptic, work);
	u16 mag;
	u8 reg08 = 0;

	mutex_lock(&h->lock);
	mag = READ_ONCE(h->pending_mag);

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

static int aw_haptic_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gpio_desc *reset;
	struct aw_haptic *h;
	u8 idh = 0, idl = 0;
	int ret;

	h = devm_kzalloc(dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;

	h->client = client;
	mutex_init(&h->lock);
	INIT_WORK(&h->work, aw_haptic_work);
	i2c_set_clientdata(client, h);

	reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(reset))
		return dev_err_probe(dev, PTR_ERR(reset), "no reset GPIO\n");
	msleep(5);

	ret = aw_read8(h, AW86938S_REG_CHIPIDH, &idh);
	if (!ret)
		ret = aw_read8(h, AW86938S_REG_CHIPIDL, &idl);
	if (ret) {
		dev_err(dev, "AW86938S @ 0x5a not responding: %d\n", ret);
		return -ENODEV;
	}

	/* Ensure motor is stopped initially */
	aw_write8(h, AW86938S_REG_PLAYCFG4, 0x02);

	h->input = devm_input_allocate_device(dev);
	if (!h->input)
		return -ENOMEM;

	h->input->name = "Vivo X300 Pro Haptic Motor";
	h->input->id.bustype = BUS_I2C;
	h->input->dev.parent = dev;
	input_set_drvdata(h->input, h);
	input_set_capability(h->input, EV_FF, FF_RUMBLE);

	ret = input_ff_create_memless(h->input, NULL, aw_haptic_play);
	if (ret) {
		dev_err(dev, "input_ff_create_memless failed: %d\n", ret);
		return ret;
	}

	ret = input_register_device(h->input);
	if (ret)
		return ret;

	dev_info(dev, "AW86938S haptic motor registered (chip_id=0x%02x%02x)\n",
		 idh, idl);
	return 0;
}

static void aw_haptic_remove(struct i2c_client *client)
{
	struct aw_haptic *h = i2c_get_clientdata(client);

	input_unregister_device(h->input);
	cancel_work_sync(&h->work);
	aw_write8(h, AW86938S_REG_PLAYCFG4, 0x02);
}

static const struct of_device_id aw_haptic_of_match[] = {
	{ .compatible = "awinic,aw86938s" },
	{ }
};
MODULE_DEVICE_TABLE(of, aw_haptic_of_match);

static struct i2c_driver aw_haptic_driver = {
	.probe = aw_haptic_probe,
	.remove = aw_haptic_remove,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = aw_haptic_of_match,
	},
};
module_i2c_driver(aw_haptic_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Vivo X300 Pro AW86938S Linear Haptic Motor Driver");
