// SPDX-License-Identifier: GPL-2.0
/* Will Semiconductor WL28681 seven-output camera LDO chip */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define WL28681_ENABLE		0x03	/* bits 0-6: outputs, bit 7 is set from reset and stays so */
#define WL28681_VSEL(n)		(0x04 + (n))
#define WL28681_DISCHARGE	0x13
#define WL28681_SEQUENCE	0x14

static const struct regulator_ops wl28681_ops = {
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
};

#define WL28681_LDO(n, min) {					\
	.name = "ldo" #n,					\
	.of_match = "ldo" #n,					\
	.regulators_node = "regulators",			\
	.id = (n) - 1,						\
	.type = REGULATOR_VOLTAGE,				\
	.owner = THIS_MODULE,					\
	.ops = &wl28681_ops,					\
	.min_uV = (min),					\
	.uV_step = 8000,					\
	.n_voltages = 256,					\
	.vsel_reg = WL28681_VSEL((n) - 1),			\
	.vsel_mask = 0xff,					\
	.enable_reg = WL28681_ENABLE,				\
	.enable_mask = BIT((n) - 1),				\
	.enable_time = 1000,					\
}

static const struct regulator_desc wl28681_descs[] = {
	WL28681_LDO(1, 8000), WL28681_LDO(2, 8000),
	WL28681_LDO(3, 1372000), WL28681_LDO(4, 1372000), WL28681_LDO(5, 1372000),
	WL28681_LDO(6, 1372000), WL28681_LDO(7, 1372000),
};

static const struct regmap_config wl28681_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x20,
};

static int wl28681_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct regulator_config config = { .dev = dev };
	struct gpio_desc *reset;
	struct regmap *map;
	unsigned int id;
	int i, ret;

	reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(reset))
		return dev_err_probe(dev, PTR_ERR(reset), "reset line\n");
	usleep_range(2000, 3000);

	map = devm_regmap_init_i2c(client, &wl28681_regmap);
	if (IS_ERR(map))
		return PTR_ERR(map);
	ret = regmap_read(map, 0, &id);
	if (ret)
		return dev_err_probe(dev, ret, "chip does not answer\n");
	ret = regmap_write(map, WL28681_DISCHARGE, 0x59);
	if (!ret)
		ret = regmap_write(map, WL28681_SEQUENCE, 0x25);
	if (ret)
		return ret;

	config.regmap = map;
	for (i = 0; i < ARRAY_SIZE(wl28681_descs); i++) {
		struct regulator_dev *rdev = devm_regulator_register(dev, &wl28681_descs[i], &config);

		if (IS_ERR(rdev))
			return dev_err_probe(dev, PTR_ERR(rdev), "%s\n", wl28681_descs[i].name);
	}
	dev_info(dev, "chip %02x\n", id);
	return 0;
}

static const struct of_device_id wl28681_of_match[] = {
	{ .compatible = "willsemi,wl28681" },
	{ }
};
MODULE_DEVICE_TABLE(of, wl28681_of_match);

static struct i2c_driver wl28681_driver = {
	.driver = {
		.name = "wl28681",
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
		.of_match_table = wl28681_of_match,
	},
	.probe = wl28681_probe,
};
module_i2c_driver(wl28681_driver);

MODULE_DESCRIPTION("WL28681 camera LDO driver");
MODULE_LICENSE("GPL");
