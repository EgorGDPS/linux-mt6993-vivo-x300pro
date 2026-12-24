// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal MediaTek SPMI PMIC core driver providing a shared 16-bit/8-bit
 * extended SPMI regmap and populating OF child devices (e.g. eUSB2 repeater
 * on MT6379, vs-voter register access on MT6661).
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_platform.h>
#include <linux/pm_wakeirq.h>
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

/* Interrupt groups: enable registers are 3 apart, status registers 1 apart. */
#define MT6661_RCS_INT_DONE		0x041c
#define MT6661_PSC_INT_CON0		0x090f
#define MT6661_PSC_INT_STATUS0		0x091b
/* Power key and volume-down key, press and release */
#define MT6661_KEY_INTS			(BIT(0) | BIT(2) | BIT(3) | BIT(5))

static const struct {
	u16 con, sta;
	u8 num;
} mt6661_int_groups[] = {
	{ 0x1415, 0x142d, 4 },					/* bucks */
	{ 0x1e14, 0x1e2c, 4 },					/* LDOs */
	{ MT6661_PSC_INT_CON0, MT6661_PSC_INT_STATUS0, 2 },	/* keys, charger, voltage */
	{ 0x002e, 0x003a, 2 },					/* bus errors */
	{ 0x0f91, 0x0f97, 1 },					/* ADC */
};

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

static irqreturn_t mtk_mt6661_keys_irq(int irq, void *data)
{
	struct input_dev *input = data;
	struct mtk_mt6661_keys_state *st = input_get_drvdata(input);
	unsigned int sta = 0;

	regmap_read(st->regmap, MT6661_PSC_INT_STATUS0, &sta);
	regmap_write(st->regmap, MT6661_PSC_INT_STATUS0, sta);

	if (sta & (BIT(0) | BIT(3)))
		pm_wakeup_event(input->dev.parent, 500);
	mtk_mt6661_keys_poll(input);

	/* The chip reports nothing more until this is written. */
	regmap_write(st->regmap, MT6661_RCS_INT_DONE, 1);
	return IRQ_HANDLED;
}

static int mtk_mt6661_keys_setup_irq(struct device *dev, struct input_dev *input,
				     struct regmap *regmap)
{
	int irq, i, j, ret;

	irq = of_irq_get(dev->of_node, 0);
	if (irq <= 0)
		return irq ?: -ENXIO;

	for (i = 0; i < ARRAY_SIZE(mt6661_int_groups); i++) {
		for (j = 0; j < mt6661_int_groups[i].num; j++) {
			regmap_write(regmap, mt6661_int_groups[i].con + 3 * j, 0);
			regmap_write(regmap, mt6661_int_groups[i].sta + j, 0xff);
		}
	}
	regmap_write(regmap, MT6661_RCS_INT_DONE, 1);

	ret = devm_request_threaded_irq(dev, irq, NULL, mtk_mt6661_keys_irq,
					IRQF_ONESHOT, "mt6661-keys", input);
	if (ret)
		return ret;
	regmap_write(regmap, MT6661_PSC_INT_CON0, MT6661_KEY_INTS);

	device_init_wakeup(dev, true);
	ret = devm_pm_set_wake_irq(dev, irq);
	if (ret)
		dev_warn(dev, "power key can't wake the system: %d\n", ret);
	return 0;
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

	ret = mtk_mt6661_keys_setup_irq(dev, input, regmap);
	if (ret) {
		dev_info(dev, "mt6661_4 keys without interrupt (%d), polling\n", ret);
		ret = input_setup_polling(input, mtk_mt6661_keys_poll);
		if (ret) {
			dev_warn(dev, "mt6661_4 keys setup polling failed: %d\n", ret);
			return;
		}
		input_set_poll_interval(input, 30);
	}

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
	{ .compatible = "mediatek,mt6687" },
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
