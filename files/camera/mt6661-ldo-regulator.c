// SPDX-License-Identifier: GPL-2.0
/*
 * Low voltage outputs of the MediaTek MT6661. Only the three outputs that supply cameras are
 * described: the register layout of the others has not been checked on hardware.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>
#include <linux/spmi.h>

#define MT6661_ID	0x09	/* 0x61 */


static int mt6661_ldo_enable(struct regulator_dev *rdev)
{
	return regmap_write(rdev->regmap, rdev->desc->enable_reg + 1, rdev->desc->enable_mask);
}

static int mt6661_ldo_disable(struct regulator_dev *rdev)
{
	return regmap_write(rdev->regmap, rdev->desc->enable_reg + 2, rdev->desc->enable_mask);
}

static const struct regulator_ops mt6661_ldo_ops = {
	.enable = mt6661_ldo_enable,
	.disable = mt6661_ldo_disable,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
};

/* The rest of the phone runs from the buck too: without it the phone restarts. So no .disable. */
static const struct regulator_ops mt6661_buck_ops = {
	.enable = mt6661_ldo_enable,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_linear,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
};

#define MT6661_SUPPLY(_id, _name, _vsel, _en, _min, _step, _n, _ops) {		\
	.name = _name,					\
	.of_match = _name,				\
	.regulators_node = "regulators",		\
	.id = _id,					\
	.type = REGULATOR_VOLTAGE,			\
	.owner = THIS_MODULE,				\
	.ops = _ops,					\
	.min_uV = _min,					\
	.uV_step = _step,				\
	.n_voltages = _n,				\
	.vsel_reg = _vsel,				\
	.vsel_mask = 0xff,				\
	.enable_reg = _en,				\
	.enable_mask = BIT(0),				\
	.enable_time = 1000,				\
}

#define MT6661_LDO(id, name, vsel, en)	MT6661_SUPPLY(id, name, vsel, en, 500000, 6250, 256, &mt6661_ldo_ops)
#define MT6661_BUCK(id, name, vsel, en)	MT6661_SUPPLY(id, name, vsel, en, 0, 5000, 241, &mt6661_buck_ops)

static const struct regulator_desc mt6661_ldos[] = {
	MT6661_LDO(0, "lnc0-8", 0x24b, 0x2087),
	MT6661_LDO(1, "lnc0-10", 0x24d, 0x2007),
	MT6661_BUCK(2, "buck5", 0x244, 0x1687),
};

static const struct regmap_config mt6661_ldo_regmap = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_register = 0x2fff,
};

static int mt6661_ldo_probe(struct spmi_device *sdev)
{
	struct device *dev = &sdev->dev;
	struct regulator_config config = { .dev = dev };
	unsigned int id;
	int i, ret;

	config.regmap = devm_regmap_init_spmi_ext(sdev, &mt6661_ldo_regmap);
	if (IS_ERR(config.regmap))
		return PTR_ERR(config.regmap);
	ret = regmap_read(config.regmap, MT6661_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "chip does not answer\n");
	if (id != 0x61)
		return dev_err_probe(dev, -ENODEV, "unexpected chip %02x\n", id);

	for (i = 0; i < ARRAY_SIZE(mt6661_ldos); i++) {
		struct regulator_dev *rdev = devm_regulator_register(dev, &mt6661_ldos[i], &config);

		if (IS_ERR(rdev))
			return dev_err_probe(dev, PTR_ERR(rdev), "%s\n", mt6661_ldos[i].name);
	}
	return 0;
}

static const struct of_device_id mt6661_ldo_of_match[] = {
	{ .compatible = "mediatek,mt6661-ldo" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6661_ldo_of_match);

static struct spmi_driver mt6661_ldo_driver = {
	.driver = {
		.name = "mt6661-ldo",
		.of_match_table = mt6661_ldo_of_match,
	},
	.probe = mt6661_ldo_probe,
};
module_spmi_driver(mt6661_ldo_driver);

MODULE_DESCRIPTION("MediaTek MT6661 camera LDO driver");
MODULE_LICENSE("GPL");
