// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal MediaTek SPMI PMIC core driver providing a shared 16-bit/8-bit
 * extended SPMI regmap and populating OF child devices (e.g. eUSB2 repeater
 * on MT6379, vs-voter register access on MT6661).
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/spmi.h>

static const struct regmap_config mtk_spmi_pmic_regmap_config = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_register = 0xffff,
	.fast_io = true,
};

static void mtk_mt6661_enable_touch_rails(struct device *dev,
					  struct regmap *regmap)
{
	unsigned int vio_sel = 0, vio_en = 0, avdd_sel = 0, avdd_en = 0;

	/*
	 * Enable MT6661_3 touch rails using SET registers (enable_reg + 1):
	 *   LN60_5 (vtouch, 1.8V):     vsel=0x0248 (0xd0), en=0x1f87 (SET 0x1f88)
	 *   LD20_2 (avddvtouch, 3.0V): vsel=0x1e60 (0x0a), en=0x1ec7 (SET 0x1ec8)
	 */
	regmap_read(regmap, 0x0248, &vio_sel);
	regmap_read(regmap, 0x1f87, &vio_en);
	regmap_read(regmap, 0x1e60, &avdd_sel);
	regmap_read(regmap, 0x1ec7, &avdd_en);
	dev_info(dev, "mt6661_3 touch rails before: vio_sel=0x%02x vio_en=0x%02x avdd_sel=0x%02x avdd_en=0x%02x\n",
		 vio_sel, vio_en, avdd_sel, avdd_en);

	if ((vio_sel & 0xf0) != 0xd0)
		regmap_write(regmap, 0x0248, 0xd0);
	regmap_write(regmap, 0x1f88, 0x01);
	usleep_range(1000, 1500);

	regmap_update_bits(regmap, 0x1e60, 0x0f, 0x0a);
	usleep_range(200, 500);
	regmap_write(regmap, 0x1ec8, 0x01);
	usleep_range(1500, 2000);

	regmap_read(regmap, 0x0248, &vio_sel);
	regmap_read(regmap, 0x1f87, &vio_en);
	regmap_read(regmap, 0x1e60, &avdd_sel);
	regmap_read(regmap, 0x1ec7, &avdd_en);
	dev_info(dev, "mt6661_3 touch rails after:  vio_sel=0x%02x vio_en=0x%02x avdd_sel=0x%02x avdd_en=0x%02x\n",
		 vio_sel, vio_en, avdd_sel, avdd_en);
}

/* TOPSTATUS contains active-low PWRKEY and HOMEKEY2. Bit 2 is CHRDET. */
#define MT6661_4_PMIC_DEB_REG		0x0023
#define MT6661_4_PWRKEY_BIT		BIT(1)
#define MT6661_4_VOLUMEDOWN_BIT		BIT(4)

struct mtk_mt6661_keys_state {
	struct regmap *regmap;
	bool pwr_armed;
	bool vdn_armed;
};

static void mtk_mt6661_keys_poll(struct input_dev *input)
{
	struct mtk_mt6661_keys_state *st = input_get_drvdata(input);
	unsigned int val = 0;

	if (regmap_read(st->regmap, MT6661_4_PMIC_DEB_REG, &val))
		return;

	if (val & MT6661_4_PWRKEY_BIT)
		st->pwr_armed = true;
	if (val & MT6661_4_VOLUMEDOWN_BIT)
		st->vdn_armed = true;

	if (st->pwr_armed)
		input_report_key(input, KEY_POWER,
				 !(val & MT6661_4_PWRKEY_BIT));
	if (st->vdn_armed)
		input_report_key(input, KEY_VOLUMEDOWN,
				 !(val & MT6661_4_VOLUMEDOWN_BIT));
	input_sync(input);
}

static void mtk_mt6661_register_keys(struct device *dev, struct regmap *regmap)
{
	struct mtk_mt6661_keys_state *st;
	struct input_dev *input;
	unsigned int val = 0;
	int ret;

	ret = regmap_read(regmap, MT6661_4_PMIC_DEB_REG, &val);
	dev_info(dev, "mt6661_4 keys initial reg 0x%04x=0x%02x (ret=%d)\n",
		 MT6661_4_PMIC_DEB_REG, val, ret);
	if (ret)
		return;

	st = devm_kzalloc(dev, sizeof(*st), GFP_KERNEL);
	if (!st)
		return;
	st->regmap = regmap;
	st->pwr_armed = !!(val & MT6661_4_PWRKEY_BIT);
	st->vdn_armed = !!(val & MT6661_4_VOLUMEDOWN_BIT);

	input = devm_input_allocate_device(dev);
	if (!input)
		return;

	input->name = "mt6661-pmic-keys";
	input->phys = "mt6661-pmic/input0";
	input_set_drvdata(input, st);
	input_set_capability(input, EV_KEY, KEY_POWER);
	input_set_capability(input, EV_KEY, KEY_VOLUMEDOWN);

	ret = input_setup_polling(input, mtk_mt6661_keys_poll);
	if (ret) {
		dev_warn(dev, "mt6661_4 keys setup polling failed: %d\n", ret);
		return;
	}
	input_set_poll_interval(input, 30);

	ret = input_register_device(input);
	if (ret)
		dev_warn(dev, "mt6661_4 keys register failed: %d\n", ret);
}

static int mtk_spmi_pmic_probe(struct spmi_device *sdev)
{
	struct regmap *regmap;
	unsigned int cid1 = 0;

	regmap = devm_regmap_init_spmi_ext(sdev, &mtk_spmi_pmic_regmap_config);
	if (IS_ERR(regmap))
		return PTR_ERR(regmap);

	regmap_read(regmap, 0x0009, &cid1);
	dev_info(&sdev->dev, "MTK SPMI PMIC probed (usid=0x%02x cid=0x%02x)\n",
		 sdev->usid, cid1);

	if (sdev->usid == 0x03)
		mtk_mt6661_enable_touch_rails(&sdev->dev, regmap);
	else if (sdev->usid == 0x04)
		mtk_mt6661_register_keys(&sdev->dev, regmap);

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
