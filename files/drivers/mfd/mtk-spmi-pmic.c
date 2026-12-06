// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal MediaTek SPMI PMIC core driver providing a shared 16-bit/8-bit
 * extended SPMI regmap and populating OF child devices (e.g. eUSB2 repeater
 * on MT6379, vs-voter register access on MT6661).
 */

#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of_platform.h>
#include <linux/regmap.h>
#include <linux/spmi.h>

static const struct regmap_config mtk_spmi_pmic_regmap_config = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_register = 0xffff,
	.fast_io = true,
};

static int mtk_spmi_pmic_probe(struct spmi_device *sdev)
{
	struct regmap *regmap;

	regmap = devm_regmap_init_spmi_ext(sdev, &mtk_spmi_pmic_regmap_config);
	if (IS_ERR(regmap))
		return PTR_ERR(regmap);

	dev_info(&sdev->dev, "MTK SPMI PMIC probed (usid=0x%02x)\n", sdev->usid);

	return devm_of_platform_populate(&sdev->dev);
}

static const struct of_device_id mtk_spmi_pmic_of_match[] = {
	{ .compatible = "mediatek,mt6379" },
	{ .compatible = "mediatek,mt6661" },
	{ }
};
MODULE_DEVICE_TABLE(of, mtk_spmi_pmic_of_match);

static struct spmi_driver mtk_spmi_pmic_driver = {
	.driver = {
		.name = "mtk-spmi-pmic",
		.of_match_table = mtk_spmi_pmic_of_match,
	},
	.probe = mtk_spmi_pmic_probe,
};
module_spmi_driver(mtk_spmi_pmic_driver);

MODULE_DESCRIPTION("MediaTek SPMI PMIC Core Driver");
MODULE_LICENSE("GPL");
