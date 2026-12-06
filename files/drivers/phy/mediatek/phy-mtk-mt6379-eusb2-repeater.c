// SPDX-License-Identifier: GPL-2.0
/*
 * MediaTek MT6379 eUSB2 Repeater PHY driver
 */

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/math.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/phy/phy.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#define MT6379_REG_DEV_INFO		0x0000
#define MT6379_EFUSE_INTR_TERM		0x0323
#define MT6379_EFUSE_TERM_RXSQ		0x0324
#define MT6379_EFUSE_HSRX_EQ		0x0325
#define MT6379_EFUSE_HSTX_PE		0x0326
#define MT6379_EFUSE_TX_GAIN		0x0327
#define MT6379_EFUSE_TRIM0		0x0381
#define MT6379_EFUSE_TRIM1		0x0382

#define EUSB2_RG_EN_EUSB		0x00
#define EUSB2_RG_RSVD_03		0x03
#define EUSB2_RG_VRT_SEL		0x10
#define EUSB2_RG_INTR_CAL		0x11
#define EUSB2_RG_REV_12			0x12
#define EUSB2_RG_EFUSE_13		0x13
#define EUSB2_RG_USB20_FS_SR		0x14
#define EUSB2_RG_REV_17			0x17
#define EUSB2_RG_SQTH_DISCTH		0x18
#define EUSB2_RG_REV_19			0x19
#define EUSB2_RG_TERM_CAL		0x1a
#define EUSB2_RG_EQ_PE			0x1b
#define EUSB2_RG_REV_20			0x20
#define EUSB2_RG_EFUSE_21		0x21
#define EUSB2_RG_EFUSE_22		0x22
#define EUSB2_RG_REV_24			0x24
#define EUSB2_RG_FSRX_HYS_SEL		0x27
#define EUSB2_RG_EFUSE_28		0x28
#define EUSB2_RG_EFUSE_29		0x29
#define EUSB2_RG_EFUSE_2A		0x2a
#define EUSB2_RG_EFUSE_30		0x30
#define EUSB2_RG_REV_31			0x31
#define EUSB2_RG_REV_34			0x34
#define EUSB2_RG_REV_35			0x35
#define EUSB2_RG_REV_88			0x88
#define EUSB2_RG_REV_89			0x89
#define EUSB2_RG_REV_8A			0x8a
#define EUSB2_RG_REV_8B			0x8b
#define EUSB2_RG_REV_8E			0x8e
#define EUSB2_RG_REV_92			0x92
#define EUSB2_RG_REV_94			0x94
#define EUSB2_RG_REV_A5			0xa5

struct mt6379_eusb2_tuning {
	int vrt_sel;
	int rx_sqth;
	int discth;
	int pre_emphasis;
	int equalization;
	int intr_ofs;
	int term_ofs;
};

struct mt6379_eusb2_repeater {
	struct device *dev;
	struct regmap *regmap;
	struct phy *phy;
	u16 base;
	u32 intr_cal;
	u32 term_cal;
	int usb20_fs_sr;
	int fsrx_hys_sel;
	int submode;
	struct mt6379_eusb2_tuning dev_tune;
	struct mt6379_eusb2_tuning host_tune;
};

struct mt6379_efuse_bit {
	u8 src_bit;
	u8 reg_off;
	u8 dst_mask;
};

static const struct mt6379_efuse_bit trim0_bits[] = {
	{ 6, EUSB2_RG_EFUSE_22, BIT(0) },
	{ 5, EUSB2_RG_EFUSE_22, BIT(3) },
	{ 4, EUSB2_RG_EFUSE_22, BIT(2) },
	{ 3, EUSB2_RG_EFUSE_13, BIT(6) },
	{ 2, EUSB2_RG_EFUSE_13, BIT(5) },
	{ 1, EUSB2_RG_EFUSE_13, BIT(4) },
	{ 0, EUSB2_RG_EFUSE_13, BIT(3) },
};

static const struct mt6379_efuse_bit trim1_bits[] = {
	{ 4, EUSB2_RG_EFUSE_21, BIT(7) },
	{ 3, EUSB2_RG_EFUSE_22, BIT(7) },
	{ 2, EUSB2_RG_EFUSE_22, BIT(6) },
	{ 1, EUSB2_RG_EFUSE_22, BIT(5) },
	{ 0, EUSB2_RG_EFUSE_22, BIT(4) },
};

static void rptr_update(struct mt6379_eusb2_repeater *rptr, u16 off,
			unsigned int mask, unsigned int val)
{
	regmap_update_bits(rptr->regmap, rptr->base + off, mask, val);
}

static unsigned int rptr_efuse_read(struct mt6379_eusb2_repeater *rptr, u16 reg)
{
	unsigned int val = 0;

	regmap_read(rptr->regmap, reg, &val);
	return val;
}

static void rptr_apply_efuse_bits(struct mt6379_eusb2_repeater *rptr,
				  unsigned int efuse,
				  const struct mt6379_efuse_bit *table,
				  size_t count)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (efuse & BIT(table[i].src_bit))
			rptr_update(rptr, table[i].reg_off,
				    table[i].dst_mask, table[i].dst_mask);
	}
}

static void mt6379_eusb2_efuse_prop_set(struct mt6379_eusb2_repeater *rptr)
{
	unsigned int e0, e1, v, r325, r326, r327;

	e0 = rptr_efuse_read(rptr, MT6379_EFUSE_TRIM0);
	e1 = rptr_efuse_read(rptr, MT6379_EFUSE_TRIM1);
	if (e0 | e1) {
		rptr_apply_efuse_bits(rptr, e0, trim0_bits, ARRAY_SIZE(trim0_bits));
		rptr_apply_efuse_bits(rptr, e1, trim1_bits, ARRAY_SIZE(trim1_bits));
	}

	rptr_update(rptr, EUSB2_RG_REV_89, BIT(6), BIT(6));

	v = rptr_efuse_read(rptr, MT6379_EFUSE_INTR_TERM) & 0x3f;
	if (v) {
		rptr_update(rptr, EUSB2_RG_INTR_CAL, 0x3f, v);
		rptr->intr_cal = v;
	}

	e0 = rptr_efuse_read(rptr, MT6379_EFUSE_TERM_RXSQ);
	v = e0 & 0x0f;
	if (v) {
		rptr_update(rptr, EUSB2_RG_TERM_CAL, 0x0f, v);
		rptr->term_cal = v;
	}

	r325 = rptr_efuse_read(rptr, MT6379_EFUSE_HSRX_EQ);
	if (r325 & 0xf8)
		rptr_update(rptr, EUSB2_RG_EFUSE_29, 0x1f, (r325 & 0xf8) >> 3);

	r326 = rptr_efuse_read(rptr, MT6379_EFUSE_HSTX_PE);
	if (r326 & 0xf8)
		rptr_update(rptr, EUSB2_RG_EFUSE_2A, 0x1f, (r326 & 0xf8) >> 3);

	if (e0 & 0xf0)
		rptr_update(rptr, EUSB2_RG_EFUSE_28, 0xf0, e0 & 0xf0);

	r327 = rptr_efuse_read(rptr, MT6379_EFUSE_TX_GAIN) & 0x7f;
	r325 &= 0x07;
	r326 &= 0x07;
	if (r327 | r325 | r326) {
		rptr_update(rptr, EUSB2_RG_EFUSE_30, 0x7f, r327);
		rptr_update(rptr, EUSB2_RG_REV_24, 0x07, r325);
		rptr_update(rptr, EUSB2_RG_REV_24, 0x70, r326 << 4);
	}
}

static void mt6379_eusb2_apply_tuning(struct mt6379_eusb2_repeater *rptr,
				      const struct mt6379_eusb2_tuning *t)
{
	int val;

	if (t->vrt_sel != -EINVAL)
		rptr_update(rptr, EUSB2_RG_VRT_SEL, 0x70, t->vrt_sel << 4);
	if (t->rx_sqth != -EINVAL)
		rptr_update(rptr, EUSB2_RG_SQTH_DISCTH, 0x0f, t->rx_sqth);
	if (t->discth != -EINVAL)
		rptr_update(rptr, EUSB2_RG_SQTH_DISCTH, 0xf0, t->discth << 4);
	if (t->pre_emphasis != -EINVAL)
		rptr_update(rptr, EUSB2_RG_EQ_PE, 0x70, t->pre_emphasis << 4);
	if (t->equalization != -EINVAL)
		rptr_update(rptr, EUSB2_RG_EQ_PE, 0x0f, t->equalization);

	if (t->intr_ofs != -EINVAL && abs(t->intr_ofs) <= 0x3f) {
		val = (int)rptr->intr_cal + t->intr_ofs;
		if (val >= 0 && val < 0x40)
			rptr_update(rptr, EUSB2_RG_INTR_CAL, 0x3f, val);
	}

	if (t->term_ofs != -EINVAL && abs(t->term_ofs) <= 0x0f) {
		val = (int)rptr->term_cal + t->term_ofs;
		if (val >= 0 && val < 0x10)
			rptr_update(rptr, EUSB2_RG_TERM_CAL, 0x0f, val);
	}
}

static int mt6379_eusb2_power_on(struct phy *phy)
{
	struct mt6379_eusb2_repeater *rptr = phy_get_drvdata(phy);
	unsigned int chip_rev = 0;
	u8 rev;

	regmap_read(rptr->regmap, MT6379_REG_DEV_INFO, &chip_rev);
	rev = chip_rev & 0x0f;

	dev_info(rptr->dev, "%s: chip_rev=0x%02x submode=%d\n",
		 __func__, chip_rev, rptr->submode);

	rptr_update(rptr, EUSB2_RG_REV_17, 0x03, 0x00);

	if (rev > 2 && rptr->submode == 9)
		return 0;

	rptr_update(rptr, EUSB2_RG_REV_92, 0x07, 0x07);
	if (rev > 2)
		rptr_update(rptr, EUSB2_RG_REV_94, 0x02, 0x02);
	rptr_update(rptr, EUSB2_RG_REV_8B, 0x20, 0x20);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x01, 0x01);
	rptr_update(rptr, EUSB2_RG_EN_EUSB, 0x01, 0x00);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x02, 0x00);
	rptr_update(rptr, EUSB2_RG_REV_12, 0x20, 0x00);
	udelay(300);

	mt6379_eusb2_efuse_prop_set(rptr);

	rptr_update(rptr, EUSB2_RG_SQTH_DISCTH, 0xf0, 0x60);
	if (rev <= 2) {
		rptr_update(rptr, EUSB2_RG_REV_19, 0x04, 0x00);
		rptr_update(rptr, EUSB2_RG_REV_A5, 0x10, 0x10);
	}
	if (rptr->usb20_fs_sr != -EINVAL)
		rptr_update(rptr, EUSB2_RG_USB20_FS_SR, 0x07, rptr->usb20_fs_sr);
	if (rptr->fsrx_hys_sel != -EINVAL)
		rptr_update(rptr, EUSB2_RG_FSRX_HYS_SEL, 0xc0,
			    rptr->fsrx_hys_sel << 6);
	if (rev > 2) {
		rptr_update(rptr, EUSB2_RG_REV_20, 0x04, 0x04);
		rptr_update(rptr, EUSB2_RG_REV_8A, 0x07, 0x03);
	}

	rptr_update(rptr, EUSB2_RG_REV_35, 0x06, 0x06);
	rptr_update(rptr, EUSB2_RG_REV_24, 0x10, 0x10);
	rptr_update(rptr, EUSB2_RG_REV_31, 0xff, 0x52);
	rptr_update(rptr, EUSB2_RG_REV_12, 0x20, 0x20);
	rptr_update(rptr, EUSB2_RG_REV_89, 0x80, 0x80);
	rptr_update(rptr, EUSB2_RG_REV_8B, 0x20, 0x00);
	rptr_update(rptr, EUSB2_RG_EN_EUSB, 0x01, 0x01);
	udelay(100);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x01, 0x00);
	udelay(50);
	rptr_update(rptr, EUSB2_RG_REV_34, 0x01, 0x01);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x02, 0x02);
	udelay(10);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x02, 0x00);
	udelay(30);
	rptr_update(rptr, EUSB2_RG_REV_34, 0x01, 0x00);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x02, 0x02);
	udelay(100);
	rptr_update(rptr, EUSB2_RG_REV_89, 0x80, 0x00);

	if (rev >= 5)
		rptr_update(rptr, EUSB2_RG_REV_8E, 0x02, 0x02);

	return 0;
}

static int mt6379_eusb2_power_off(struct phy *phy)
{
	struct mt6379_eusb2_repeater *rptr = phy_get_drvdata(phy);

	rptr_update(rptr, EUSB2_RG_REV_8B, 0x20, 0x20);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x01, 0x01);
	rptr_update(rptr, EUSB2_RG_EN_EUSB, 0x01, 0x00);
	rptr_update(rptr, EUSB2_RG_RSVD_03, 0x02, 0x00);
	rptr_update(rptr, EUSB2_RG_REV_12, 0x20, 0x00);
	udelay(300);

	return 0;
}

static int mt6379_eusb2_set_mode(struct phy *phy, enum phy_mode mode, int submode)
{
	struct mt6379_eusb2_repeater *rptr = phy_get_drvdata(phy);

	rptr->submode = submode;
	dev_info(rptr->dev, "%s: mode=%d submode=%d intr_cal=%u term_cal=%u\n",
		 __func__, mode, submode, rptr->intr_cal, rptr->term_cal);
	switch (submode) {
	case 0:
		if (mode == PHY_MODE_USB_DEVICE)
			mt6379_eusb2_apply_tuning(rptr, &rptr->dev_tune);
		else if (mode == PHY_MODE_USB_HOST)
			mt6379_eusb2_apply_tuning(rptr, &rptr->host_tune);
		break;
	case 5:
		rptr_update(rptr, EUSB2_RG_REV_88, 0x48, 0x48);
		break;
	case 6:
		rptr_update(rptr, EUSB2_RG_REV_88, 0x48, 0x00);
		break;
	case 11:
		rptr_update(rptr, EUSB2_RG_EQ_PE, 0x70, 0x00);
		break;
	default:
		break;
	}

	return 0;
}

static const struct phy_ops mt6379_eusb2_repeater_ops = {
	.power_on = mt6379_eusb2_power_on,
	.power_off = mt6379_eusb2_power_off,
	.set_mode = mt6379_eusb2_set_mode,
	.owner = THIS_MODULE,
};

static int mt6379_read_int_prop(struct device *dev, const char *name)
{
	const char *str;
	u32 val32;
	int val;

	if (!device_property_read_string(dev, name, &str) &&
	    !kstrtoint(str, 10, &val))
		return val;

	if (!of_property_read_s32(dev->of_node, name, &val))
		return val;

	if (!of_property_read_u32(dev->of_node, name, &val32))
		return (int)val32;

	return -EINVAL;
}

static void mt6379_parse_tuning(struct device *dev,
				struct mt6379_eusb2_tuning *t,
				const char *prefix)
{
	char prop[48];
	u32 val;

	t->vrt_sel = -EINVAL;
	t->rx_sqth = -EINVAL;
	t->discth = -EINVAL;
	t->pre_emphasis = -EINVAL;
	t->equalization = -EINVAL;

	snprintf(prop, sizeof(prop), "mediatek,%svrt-sel", prefix);
	if (!of_property_read_u32(dev->of_node, prop, &val))
		t->vrt_sel = val;

	snprintf(prop, sizeof(prop), "mediatek,%srx-sqth", prefix);
	if (!of_property_read_u32(dev->of_node, prop, &val))
		t->rx_sqth = val;

	snprintf(prop, sizeof(prop), "mediatek,%sdiscth", prefix);
	if (!of_property_read_u32(dev->of_node, prop, &val))
		t->discth = val;

	snprintf(prop, sizeof(prop), "mediatek,%spre-emphasis", prefix);
	if (!of_property_read_u32(dev->of_node, prop, &val))
		t->pre_emphasis = val;

	snprintf(prop, sizeof(prop), "mediatek,%sequalization", prefix);
	if (!of_property_read_u32(dev->of_node, prop, &val))
		t->equalization = val;

	snprintf(prop, sizeof(prop), "mediatek,%sintr-ofs", prefix);
	t->intr_ofs = mt6379_read_int_prop(dev, prop);

	snprintf(prop, sizeof(prop), "mediatek,%sterm-ofs", prefix);
	t->term_ofs = mt6379_read_int_prop(dev, prop);
}

static int mt6379_eusb2_repeater_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6379_eusb2_repeater *rptr;
	struct phy_provider *provider;
	u32 base = 0;
	int ret;

	rptr = devm_kzalloc(dev, sizeof(*rptr), GFP_KERNEL);
	if (!rptr)
		return -ENOMEM;

	rptr->dev = dev;
	rptr->regmap = dev_get_regmap(dev->parent, NULL);
	if (!rptr->regmap)
		return dev_err_probe(dev, -ENODEV, "Failed to get parent regmap\n");

	ret = of_property_read_u32(dev->of_node, "reg", &base);
	if (ret)
		return dev_err_probe(dev, ret, "Missing repeater base reg\n");
	rptr->base = (u16)base;

	rptr->usb20_fs_sr = -EINVAL;
	if (!of_property_read_u32(dev->of_node, "mediatek,usb20-fs-sr", &base))
		rptr->usb20_fs_sr = base;

	rptr->fsrx_hys_sel = -EINVAL;
	if (!of_property_read_u32(dev->of_node, "mediatek,eusb20-fsrx-hys-sel", &base))
		rptr->fsrx_hys_sel = base;

	mt6379_parse_tuning(dev, &rptr->dev_tune, "");
	mt6379_parse_tuning(dev, &rptr->host_tune, "host-");

	regmap_read(rptr->regmap, rptr->base + EUSB2_RG_INTR_CAL, &rptr->intr_cal);
	rptr->intr_cal &= 0x3f;
	regmap_read(rptr->regmap, rptr->base + EUSB2_RG_TERM_CAL, &rptr->term_cal);
	rptr->term_cal &= 0x0f;

	rptr->phy = devm_phy_create(dev, NULL, &mt6379_eusb2_repeater_ops);
	if (IS_ERR(rptr->phy))
		return dev_err_probe(dev, PTR_ERR(rptr->phy),
				     "Failed to create repeater PHY\n");

	phy_set_drvdata(rptr->phy, rptr);
	provider = devm_of_phy_provider_register(dev, of_phy_simple_xlate);
	if (IS_ERR(provider))
		return dev_err_probe(dev, PTR_ERR(provider),
				     "Failed to register repeater PHY provider\n");

	{
		u32 reg_0e_before = 0, reg_0e_after = 0;

		regmap_read(rptr->regmap, 0x000e, &reg_0e_before);
		regmap_update_bits(rptr->regmap, 0x000e, 0x02, 0x00);
		regmap_read(rptr->regmap, 0x000e, &reg_0e_after);
		dev_info(dev,
			 "MT6379 eUSB2 repeater probed at 0x%x reg0e=0x%x->0x%x\n",
			 rptr->base, reg_0e_before, reg_0e_after);
	}
	return 0;
}

static const struct of_device_id mt6379_eusb2_repeater_of_match[] = {
	{ .compatible = "mtk,mt6379-eusb2-repeater" },
	{ .compatible = "mediatek,mt6379-eusb2-repeater" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6379_eusb2_repeater_of_match);

static struct platform_driver mt6379_eusb2_repeater_driver = {
	.probe = mt6379_eusb2_repeater_probe,
	.driver = {
		.name = "mt6379-eusb2-repeater",
		.of_match_table = mt6379_eusb2_repeater_of_match,
	},
};
module_platform_driver(mt6379_eusb2_repeater_driver);

MODULE_DESCRIPTION("MediaTek MT6379 eUSB2 Repeater PHY driver");
MODULE_LICENSE("GPL");
