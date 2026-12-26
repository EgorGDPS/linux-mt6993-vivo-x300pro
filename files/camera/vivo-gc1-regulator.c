// SPDX-License-Identifier: GPL-2.0
/*
 * Power for the "GC1" imaging chip of the vivo X300 Pro.
 *
 * The chip listens on the MIPI link between the main camera and the SoC. Without power its
 * inputs pull two of the three lanes down, so it has to be on whenever that camera runs,
 * even though nothing here uses it. Its core voltage comes from channel 4 of a MAX77812,
 * which has no other user on this phone. Order and delays are those of the vendor's system.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define MAX77812_EN_CTRL	0x06
#define MAX77812_EN_M4		BIT(6)
#define MAX77812_M4_VOUT	0x26	/* 250 mV + 5 mV * n */

struct gc1_power {
	struct regmap *regmap;
	struct regulator *vdd12;
	struct gpio_desc *core, *vdd18, *mipi, *reset;
	bool on;
};

static const struct reg_sequence gc1_core_setup[] = {
	{ 0x33, 0x22 }, { 0x34, 0x22 },			/* ramp speeds */
	{ 0x23, 0x1e }, { 0x2b, 0x1e }, { 0x27, 0x64 },
	{ MAX77812_M4_VOUT, 0x1e }, { 0x2a, 0x1e },	/* start at 400 mV */
	{ 0x0f, 0x61 },
};

static void gc1_core_off(struct gc1_power *gc1)
{
	regmap_clear_bits(gc1->regmap, MAX77812_EN_CTRL, MAX77812_EN_M4);
	usleep_range(1000, 1200);
	gpiod_set_value_cansleep(gc1->core, 0);
}

static int gc1_enable(struct regulator_dev *rdev)
{
	struct gc1_power *gc1 = rdev_get_drvdata(rdev);
	int ret;

	gpiod_set_value_cansleep(gc1->core, 1);
	usleep_range(400, 500);
	ret = regmap_multi_reg_write(gc1->regmap, gc1_core_setup, ARRAY_SIZE(gc1_core_setup));
	if (!ret)
		ret = regmap_set_bits(gc1->regmap, 0x2f, 0x02);
	if (!ret)
		ret = regmap_set_bits(gc1->regmap, MAX77812_EN_CTRL, MAX77812_EN_M4);
	if (!ret)
		ret = regmap_write(gc1->regmap, MAX77812_M4_VOUT, 100);	/* 750 mV */
	if (ret)
		goto err_core;
	usleep_range(1500, 1700);

	gpiod_set_value_cansleep(gc1->vdd18, 1);
	usleep_range(2000, 2200);
	ret = regulator_enable(gc1->vdd12);
	if (ret)
		goto err_vdd18;
	usleep_range(1200, 1400);
	gpiod_set_value_cansleep(gc1->mipi, 1);
	usleep_range(1400, 1600);
	gpiod_set_value_cansleep(gc1->reset, 0);
	gc1->on = true;
	return 0;

err_vdd18:
	gpiod_set_value_cansleep(gc1->vdd18, 0);
	usleep_range(5000, 5500);
err_core:
	gc1_core_off(gc1);
	return ret;
}

static int gc1_disable(struct regulator_dev *rdev)
{
	struct gc1_power *gc1 = rdev_get_drvdata(rdev);

	gpiod_set_value_cansleep(gc1->reset, 1);
	gpiod_set_value_cansleep(gc1->mipi, 0);
	usleep_range(2000, 2200);
	regulator_disable(gc1->vdd12);
	usleep_range(9000, 9500);
	gpiod_set_value_cansleep(gc1->vdd18, 0);
	usleep_range(6000, 6500);
	gc1_core_off(gc1);
	gc1->on = false;
	return 0;
}

static int gc1_is_enabled(struct regulator_dev *rdev)
{
	struct gc1_power *gc1 = rdev_get_drvdata(rdev);

	return gc1->on;
}

static const struct regulator_ops gc1_ops = {
	.enable = gc1_enable,
	.disable = gc1_disable,
	.is_enabled = gc1_is_enabled,
};

static const struct regulator_desc gc1_desc = {
	.name = "gc1",
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.ops = &gc1_ops,
};

static const struct regmap_config gc1_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static int gc1_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct regulator_config config = { .dev = dev, .of_node = dev->of_node };
	struct regulator_dev *rdev;
	struct gc1_power *gc1;

	gc1 = devm_kzalloc(dev, sizeof(*gc1), GFP_KERNEL);
	if (!gc1)
		return -ENOMEM;
	gc1->regmap = devm_regmap_init_i2c(client, &gc1_regmap);
	if (IS_ERR(gc1->regmap))
		return PTR_ERR(gc1->regmap);
	gc1->vdd12 = devm_regulator_get(dev, "vdd12");
	if (IS_ERR(gc1->vdd12))
		return dev_err_probe(dev, PTR_ERR(gc1->vdd12), "vdd12\n");
	gc1->core = devm_gpiod_get(dev, "enable", GPIOD_OUT_LOW);
	if (IS_ERR(gc1->core))
		return dev_err_probe(dev, PTR_ERR(gc1->core), "enable\n");
	gc1->vdd18 = devm_gpiod_get(dev, "vdd18", GPIOD_OUT_LOW);
	if (IS_ERR(gc1->vdd18))
		return dev_err_probe(dev, PTR_ERR(gc1->vdd18), "vdd18\n");
	gc1->mipi = devm_gpiod_get(dev, "mipi", GPIOD_OUT_LOW);
	if (IS_ERR(gc1->mipi))
		return dev_err_probe(dev, PTR_ERR(gc1->mipi), "mipi\n");
	gc1->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(gc1->reset))
		return dev_err_probe(dev, PTR_ERR(gc1->reset), "reset\n");

	config.driver_data = gc1;
	config.init_data = of_get_regulator_init_data(dev, dev->of_node, &gc1_desc);
	rdev = devm_regulator_register(dev, &gc1_desc, &config);
	if (IS_ERR(rdev))
		return dev_err_probe(dev, PTR_ERR(rdev), "regulator\n");
	return 0;
}

static const struct of_device_id gc1_of_match[] = {
	{ .compatible = "vivo,gc1-power" },
	{ }
};
MODULE_DEVICE_TABLE(of, gc1_of_match);

static struct i2c_driver gc1_driver = {
	.driver = {
		.name = "vivo-gc1-regulator",
		.of_match_table = gc1_of_match,
	},
	.probe = gc1_probe,
};
module_i2c_driver(gc1_driver);

MODULE_DESCRIPTION("vivo GC1 imaging chip power");
MODULE_LICENSE("GPL");
