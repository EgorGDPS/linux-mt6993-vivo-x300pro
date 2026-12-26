// SPDX-License-Identifier: GPL-2.0
/*
 * Outputs of the MediaTek MT6661 and MT6667 that supply cameras. The register layout of the
 * others has not been checked on hardware.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>
#include <linux/spmi.h>

#define PMIC_ID		0x09	/* 0x61: MT6661, 0x67: MT6667 */

/* Pin 1 of the MT6667; each register is followed by one that sets and one that clears bits */
#define MT6667_PIN_DIR	0x88
#define MT6667_PIN_OUT	0x94
#define MT6667_PIN_MODE	0x99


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
	.map_voltage = regulator_map_voltage_linear,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
};

/* A pin that switches an external supply */
static const struct regulator_ops mt6667_pin_ops = {
	.enable = mt6661_ldo_enable,
	.disable = mt6661_ldo_disable,
	.is_enabled = regulator_is_enabled_regmap,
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

static const unsigned int mt6661_ldc_volts[] = {
	1200000, 1500000, 1800000, 2000000, 2400000, 2500000, 2600000, 2700000,
	2800000, 2900000, 3000000, 3100000, 3200000, 3300000, 3400000, 3500000,
};

static const struct regulator_ops mt6661_ldc_ops = {
	.enable = mt6661_ldo_enable,
	.disable = mt6661_ldo_disable,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_table,
	.map_voltage = regulator_map_voltage_ascend,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
};

#define MT6661_LDC(_id, _name, _vsel, _en) {		\
	.name = _name,					\
	.of_match = _name,				\
	.regulators_node = "regulators",		\
	.id = _id,					\
	.type = REGULATOR_VOLTAGE,			\
	.owner = THIS_MODULE,				\
	.ops = &mt6661_ldc_ops,				\
	.volt_table = mt6661_ldc_volts,			\
	.n_voltages = ARRAY_SIZE(mt6661_ldc_volts),	\
	.vsel_reg = _vsel,				\
	.vsel_mask = 0x0f,	/* the rest is fine tuning */	\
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
	MT6661_LDC(3, "ldc0-3", 0x1e61, 0x1f07),
	MT6661_LDC(4, "ldc0-4", 0x1e62, 0x1f47),
};

/* These chips have other users too, and mtk-spmi-pmic looks after them */
static const struct regulator_desc mt6661_shared[] = {
	MT6661_BUCK(0, "buck5", 0x244, 0x1687),
	{
		.name = "ln60-5",
		.of_match = "ln60-5",
		.regulators_node = "regulators",
		.id = 1,
		.type = REGULATOR_VOLTAGE,
		.owner = THIS_MODULE,
		.ops = &mt6661_ldo_ops,
		.min_uV = 500000,
		.uV_step = 100000,
		.n_voltages = 16,
		.vsel_reg = 0x248,
		.vsel_mask = 0xf0,	/* the rest is fine tuning */
		.enable_reg = 0x1f87,
		.enable_mask = BIT(0),
		.enable_time = 1000,
	},
	MT6661_LDC(2, "ldc0-3", 0x1e61, 0x1f07),
	MT6661_LDC(3, "ldc0-4", 0x1e62, 0x1f47),
};

static const struct regulator_desc mt6667_pins[] = { {
	.name = "pin1",
	.of_match = "pin1",
	.regulators_node = "regulators",
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.ops = &mt6667_pin_ops,
	.enable_reg = MT6667_PIN_OUT,
	.enable_mask = BIT(0),
	.enable_time = 1000,
} };

static const struct regmap_config mt6661_ldo_regmap = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_register = 0x2fff,
};

static int pmic_register(struct device *dev, struct regmap *map, unsigned int chip,
			 const struct regulator_desc *descs, int count)
{
	struct regulator_config config = { .dev = dev, .regmap = map };
	unsigned int id, mode;
	int i, ret;

	ret = regmap_read(map, PMIC_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "chip does not answer\n");
	if (id != chip)
		return dev_err_probe(dev, -ENODEV, "unexpected chip %02x\n", id);

	if (chip == 0x67) {
		ret = regmap_read(map, MT6667_PIN_MODE, &mode);
		if (ret || (mode & 7))
			return dev_err_probe(dev, ret ?: -EBUSY, "pin 1 has another use\n");
		ret = regmap_write(map, MT6667_PIN_OUT + 2, BIT(0));
		if (!ret)
			ret = regmap_write(map, MT6667_PIN_DIR + 1, BIT(0));
		if (ret)
			return ret;
	}

	for (i = 0; i < count; i++) {
		struct device_node *list __free(device_node) = of_get_child_by_name(dev->of_node, "regulators");
		struct device_node *node __free(device_node) = of_get_child_by_name(list, descs[i].of_match);
		struct regulator_dev *rdev;

		if (!node)	/* another chip has it, or something else uses it */
			continue;
		rdev = devm_regulator_register(dev, &descs[i], &config);
		if (IS_ERR(rdev))
			return dev_err_probe(dev, PTR_ERR(rdev), "%s\n", descs[i].name);
	}
	return 0;
}

static int mt6661_ldo_probe(struct spmi_device *sdev)
{
	struct regmap *map = devm_regmap_init_spmi_ext(sdev, &mt6661_ldo_regmap);

	if (IS_ERR(map))
		return PTR_ERR(map);
	if (of_device_is_compatible(sdev->dev.of_node, "mediatek,mt6667-pin-supply"))
		return pmic_register(&sdev->dev, map, 0x67, mt6667_pins, ARRAY_SIZE(mt6667_pins));
	return pmic_register(&sdev->dev, map, 0x61, mt6661_ldos, ARRAY_SIZE(mt6661_ldos));
}

static const struct of_device_id mt6661_ldo_of_match[] = {
	{ .compatible = "mediatek,mt6661-ldo" },
	{ .compatible = "mediatek,mt6667-pin-supply" },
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

static int mt6661_shared_probe(struct platform_device *pdev)
{
	struct regmap *map = dev_get_regmap(pdev->dev.parent, NULL);

	if (!map)
		return -ENODEV;
	return pmic_register(&pdev->dev, map, 0x61, mt6661_shared, ARRAY_SIZE(mt6661_shared));
}

static const struct of_device_id mt6661_shared_of_match[] = {
	{ .compatible = "mediatek,mt6661-camera-supply" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6661_shared_of_match);

static struct platform_driver mt6661_shared_driver = {
	.driver = {
		.name = "mt6661-camera-supply",
		.of_match_table = mt6661_shared_of_match,
	},
	.probe = mt6661_shared_probe,
};

static int __init mt6661_init(void)
{
	int ret = platform_driver_register(&mt6661_shared_driver);

	if (ret)
		return ret;
	ret = spmi_driver_register(&mt6661_ldo_driver);
	if (ret)
		platform_driver_unregister(&mt6661_shared_driver);
	return ret;
}
module_init(mt6661_init);

static void __exit mt6661_exit(void)
{
	spmi_driver_unregister(&mt6661_ldo_driver);
	platform_driver_unregister(&mt6661_shared_driver);
}
module_exit(mt6661_exit);

MODULE_DESCRIPTION("MediaTek MT6661 and MT6667 camera supply driver");
MODULE_LICENSE("GPL");
