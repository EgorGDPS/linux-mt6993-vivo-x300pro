// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6379 Switching Charger & Battery Fuel Gauge Driver
 *
 * Exposes both USB charger (mt6379-usb) and battery (mt6379-battery)
 * power_supply devices using the parent MT6379 SPMI regmap and internal
 * one-shot ADC.
 */

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

/* Status & Charger Control Registers (MT6379 SPMI USID 0x0e) */
#define MT6379_REG_CHG_STAT0		0x0070
#define MT6379_ST_PWR_RDY_MASK		BIT(0)

#define MT6379_REG_CHG_IBUS_AICR	0x0109
#define MT6379_AICR_MIN_MA		100
#define MT6379_AICR_STEP_MA		25
#define MT6379_AICR_MAX_SEL		167	/* 4275 mA */
#define MT6379_AICR_SAFE_MAX_MA		3000

#define MT6379_REG_CHG_VBUS_MIVR	0x010b
#define MT6379_MIVR_MIN_MV		3900
#define MT6379_MIVR_STEP_MV		100
#define MT6379_MIVR_MAX_SEL		181

#define MT6379_REG_CHG_VCHG		0x010e
#define MT6379_CV_MASK			GENMASK(6, 0)
#define MT6379_CV_MIN_MV		3900
#define MT6379_CV_STEP_MV		10
#define MT6379_CV_MAX_SEL		81	/* 4710 mV */

#define MT6379_REG_CHG_ICHG		0x010f
#define MT6379_CC_MASK			GENMASK(6, 0)
#define MT6379_CC_MIN_SEL		6	/* 300 mA */
#define MT6379_CC_MAX_SEL		60	/* 3000 mA safe cap */
#define MT6379_CC_STEP_MA		50

#define MT6379_REG_CHG_IEOC		0x0111
#define MT6379_IEOC_MASK		GENMASK(5, 0)
#define MT6379_IEOC_MIN_MA		100
#define MT6379_IEOC_STEP_MA		50

#define MT6379_REG_CHG_TOP1		0x0114
#define MT6379_F_HZ_MASK		BIT(6)
#define MT6379_F_BUCK_EN_MASK		BIT(5)
#define MT6379_F_CHG_EN_MASK		BIT(4)
#define MT6379_F_WDT_EN_MASK		BIT(3)
#define MT6379_F_WDT_RST_MASK		BIT(2)

#define MT6379_REG_CHG_STAT		0x0121
#define MT6379_IC_STAT_MASK		GENMASK(3, 0)
#define MT6379_IC_STAT_DONE		7
#define MT6379_IC_STAT_FAULT		8
#define MT6379_IC_STAT_OTG		15

/* One-shot ADC Registers */
#define MT6379_REG_ADC_EN		0x014e
#define MT6379_REG_ADC_ONE_SHOT		0x014f
#define MT6379_ADC_ONE_SHOT_MASK	GENMASK(4, 0)
#define MT6379_REG_ADC_RPT_CH		0x0155
#define MT6379_ADC_RPT_CH_MASK		GENMASK(4, 0)
#define MT6379_REG_ADC_RPT_DATA		0x0156	/* 2 bytes, big-endian */

/* ADC Channel indices (verified against stock mt6379-adc.ko) */
#define MT6379_ADC_CHGVIN		1	/* mV */
#define MT6379_ADC_VSYS			3	/* mV */
#define MT6379_ADC_VBAT			4	/* mV */
#define MT6379_ADC_IBUS			5	/* mA */
#define MT6379_ADC_IBAT			6	/* mA */
#define MT6379_ADC_TEMPJC		8	/* degC = raw - 64 */
#define MT6379_ADC_TS			10	/* battery NTC */
#define MT6379_ADC_PDVBUS		11	/* mV */

/* BC1.2 Port Status */
#define MT6379_REG_BC12_STAT		0x0601
#define MT6379_PORT_STAT_MASK		GENMASK(3, 0)

#define MT6379_POLL_INTERVAL_MS		5000

struct mt6379_ocv_point {
	int ocv_mv;
	int soc;
};

/*
 * Single-cell high-voltage Li-ion / Si-C OCV-to-SOC table (25C),
 * derived from MT6993 battery0-profile-t1 and scaled to 4.46V CV.
 */
static const struct mt6379_ocv_point mt6379_ocv_table[] = {
	{ 4420, 100 },
	{ 4340,  95 },
	{ 4265,  90 },
	{ 4195,  85 },
	{ 4125,  80 },
	{ 4060,  75 },
	{ 4004,  70 },
	{ 3948,  65 },
	{ 3899,  60 },
	{ 3868,  55 },
	{ 3843,  50 },
	{ 3820,  45 },
	{ 3798,  40 },
	{ 3768,  35 },
	{ 3736,  30 },
	{ 3710,  25 },
	{ 3685,  20 },
	{ 3630,  15 },
	{ 3550,  10 },
	{ 3448,   5 },
	{ 3300,   0 },
};

struct mt6379_charger {
	struct device *dev;
	struct regmap *regmap;
	struct mutex adc_lock;
	struct power_supply *usb_psy;
	struct power_supply *bat_psy;
	struct delayed_work poll_work;

	int boot_cv_mv;		/* Safe max CV preserved from bootloader */
	int smoothed_soc;	/* Filtered SOC (0..100), -1 if uninitialized */
	int last_online;
	int last_status;
	int last_soc;
};

static int mt6379_adc_read(struct mt6379_charger *chg, u8 ch, int *val)
{
	unsigned int regval = 0;
	__be16 raw = 0;
	unsigned long deadline;
	int ret;

	mutex_lock(&chg->adc_lock);

	ret = regmap_write(chg->regmap, MT6379_REG_ADC_ONE_SHOT, ch);
	if (ret)
		goto out;

	usleep_range(4400, 6600);

	deadline = jiffies + msecs_to_jiffies(50);
	do {
		ret = regmap_read(chg->regmap, MT6379_REG_ADC_ONE_SHOT, &regval);
		if (ret)
			goto out;
		if ((regval & MT6379_ADC_ONE_SHOT_MASK) == 0)
			break;
		usleep_range(1000, 1500);
	} while (time_before(jiffies, deadline));

	if (regval & MT6379_ADC_ONE_SHOT_MASK) {
		ret = -ETIMEDOUT;
		goto out;
	}

	ret = regmap_update_bits(chg->regmap, MT6379_REG_ADC_RPT_CH,
				 MT6379_ADC_RPT_CH_MASK, ch);
	if (ret)
		goto out;

	usleep_range(1000, 1200);

	ret = regmap_raw_read(chg->regmap, MT6379_REG_ADC_RPT_DATA, &raw, sizeof(raw));
	if (ret)
		goto out;

	*val = be16_to_cpu(raw);

out:
	mutex_unlock(&chg->adc_lock);
	return ret;
}

static int mt6379_get_online(struct mt6379_charger *chg, int *online)
{
	unsigned int val = 0;
	int ret;

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_STAT0, &val);
	if (ret)
		return ret;

	*online = !!(val & MT6379_ST_PWR_RDY_MASK);
	return 0;
}

static int mt6379_get_status(struct mt6379_charger *chg, int *status)
{
	unsigned int stat0 = 0, ic_stat = 0, top1 = 0;
	int ret;

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_STAT0, &stat0);
	if (ret)
		return ret;

	if (!(stat0 & MT6379_ST_PWR_RDY_MASK)) {
		*status = POWER_SUPPLY_STATUS_DISCHARGING;
		return 0;
	}

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_STAT, &ic_stat);
	if (ret)
		return ret;
	ic_stat &= MT6379_IC_STAT_MASK;

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_TOP1, &top1);
	if (ret)
		return ret;

	if (ic_stat == MT6379_IC_STAT_DONE) {
		*status = POWER_SUPPLY_STATUS_FULL;
	} else if (ic_stat <= 6) {
		*status = (top1 & MT6379_F_CHG_EN_MASK) ?
			  POWER_SUPPLY_STATUS_CHARGING :
			  POWER_SUPPLY_STATUS_NOT_CHARGING;
	} else if (ic_stat == MT6379_IC_STAT_OTG) {
		*status = POWER_SUPPLY_STATUS_DISCHARGING;
	} else {
		*status = POWER_SUPPLY_STATUS_NOT_CHARGING;
	}

	return 0;
}

static int mt6379_get_aicr_ua(struct mt6379_charger *chg, int *ua)
{
	unsigned int val = 0;
	int ret;

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_IBUS_AICR, &val);
	if (ret)
		return ret;

	*ua = (MT6379_AICR_MIN_MA + (val & 0xff) * MT6379_AICR_STEP_MA) * 1000;
	return 0;
}

static int mt6379_set_aicr_ua(struct mt6379_charger *chg, int ua)
{
	int ma = clamp(ua / 1000, MT6379_AICR_MIN_MA, MT6379_AICR_SAFE_MAX_MA);
	unsigned int sel = (ma - MT6379_AICR_MIN_MA) / MT6379_AICR_STEP_MA;

	if (sel > MT6379_AICR_MAX_SEL)
		sel = MT6379_AICR_MAX_SEL;

	return regmap_write(chg->regmap, MT6379_REG_CHG_IBUS_AICR, sel);
}

static int mt6379_get_mivr_uv(struct mt6379_charger *chg, int *uv)
{
	unsigned int val = 0;
	int ret;

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_VBUS_MIVR, &val);
	if (ret)
		return ret;

	*uv = (MT6379_MIVR_MIN_MV + (val & 0xff) * MT6379_MIVR_STEP_MV) * 1000;
	return 0;
}

static int mt6379_set_mivr_uv(struct mt6379_charger *chg, int uv)
{
	int mv = clamp(uv / 1000, MT6379_MIVR_MIN_MV, 13400);
	unsigned int sel = (mv - MT6379_MIVR_MIN_MV) / MT6379_MIVR_STEP_MV;

	if (sel > MT6379_MIVR_MAX_SEL)
		sel = MT6379_MIVR_MAX_SEL;

	return regmap_write(chg->regmap, MT6379_REG_CHG_VBUS_MIVR, sel);
}

static int mt6379_get_cc_ua(struct mt6379_charger *chg, int *ua)
{
	unsigned int val = 0;
	int ret;

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_ICHG, &val);
	if (ret)
		return ret;

	*ua = (val & MT6379_CC_MASK) * MT6379_CC_STEP_MA * 1000;
	return 0;
}

static int mt6379_set_cc_ua(struct mt6379_charger *chg, int ua)
{
	unsigned int sel = clamp(ua / (MT6379_CC_STEP_MA * 1000),
				 MT6379_CC_MIN_SEL, MT6379_CC_MAX_SEL);

	return regmap_update_bits(chg->regmap, MT6379_REG_CHG_ICHG,
				  MT6379_CC_MASK, sel);
}

static int mt6379_get_cv_uv(struct mt6379_charger *chg, int *uv)
{
	unsigned int val = 0;
	int ret;

	ret = regmap_read(chg->regmap, MT6379_REG_CHG_VCHG, &val);
	if (ret)
		return ret;

	*uv = (MT6379_CV_MIN_MV + (val & MT6379_CV_MASK) * MT6379_CV_STEP_MV) * 1000;
	return 0;
}

static int mt6379_set_cv_uv(struct mt6379_charger *chg, int uv)
{
	int max_mv = chg->boot_cv_mv > 0 ? chg->boot_cv_mv : 4460;
	int mv = clamp(uv / 1000, MT6379_CV_MIN_MV, max_mv);
	unsigned int sel = (mv - MT6379_CV_MIN_MV) / MT6379_CV_STEP_MV;

	if (sel > MT6379_CV_MAX_SEL)
		sel = MT6379_CV_MAX_SEL;

	return regmap_update_bits(chg->regmap, MT6379_REG_CHG_VCHG,
				  MT6379_CV_MASK, sel);
}

static int mt6379_ocv_to_soc(int ocv_mv)
{
	int i, n = ARRAY_SIZE(mt6379_ocv_table);

	if (ocv_mv >= mt6379_ocv_table[0].ocv_mv)
		return 100;
	if (ocv_mv <= mt6379_ocv_table[n - 1].ocv_mv)
		return 0;

	for (i = 0; i < n - 1; i++) {
		int v_hi = mt6379_ocv_table[i].ocv_mv;
		int v_lo = mt6379_ocv_table[i + 1].ocv_mv;

		if (ocv_mv <= v_hi && ocv_mv >= v_lo) {
			int s_hi = mt6379_ocv_table[i].soc;
			int s_lo = mt6379_ocv_table[i + 1].soc;

			return s_lo + ((ocv_mv - v_lo) * (s_hi - s_lo)) / (v_hi - v_lo);
		}
	}

	return 0;
}

static int mt6379_estimate_soc(struct mt6379_charger *chg, int *soc_out)
{
	int vbat_mv = 0, ibat_ma = 0, status = POWER_SUPPLY_STATUS_UNKNOWN;
	int ocv_mv, raw_soc, ret;

	ret = mt6379_get_status(chg, &status);
	if (ret)
		return ret;

	if (status == POWER_SUPPLY_STATUS_FULL) {
		chg->smoothed_soc = 100;
		*soc_out = 100;
		return 0;
	}

	ret = mt6379_adc_read(chg, MT6379_ADC_VBAT, &vbat_mv);
	if (ret)
		return ret;

	if (mt6379_adc_read(chg, MT6379_ADC_IBAT, &ibat_ma))
		ibat_ma = 0;

	/*
	 * Approximate open-circuit voltage by compensating for ~75 mOhm
	 * pack + path resistance during charging, or ~40 mV sag when discharging.
	 */
	if (status == POWER_SUPPLY_STATUS_CHARGING && ibat_ma > 0)
		ocv_mv = vbat_mv - (ibat_ma * 75) / 1000;
	else if (status == POWER_SUPPLY_STATUS_DISCHARGING)
		ocv_mv = vbat_mv + 40;
	else
		ocv_mv = vbat_mv;

	raw_soc = mt6379_ocv_to_soc(ocv_mv);

	if (chg->smoothed_soc < 0)
		chg->smoothed_soc = raw_soc;
	else
		chg->smoothed_soc = (chg->smoothed_soc * 3 + raw_soc + 2) / 4;

	*soc_out = clamp(chg->smoothed_soc, 0, 100);
	return 0;
}

/* ==================== USB Power Supply ==================== */

static enum power_supply_property mt6379_usb_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_TEMP,
};

static int mt6379_usb_get_prop(struct power_supply *psy,
			       enum power_supply_property psp,
			       union power_supply_propval *val)
{
	struct mt6379_charger *chg = power_supply_get_drvdata(psy);
	unsigned int regval = 0;
	int adc_val = 0, online = 0, ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		return mt6379_get_online(chg, &val->intval);

	case POWER_SUPPLY_PROP_STATUS:
		return mt6379_get_status(chg, &val->intval);

	case POWER_SUPPLY_PROP_USB_TYPE:
		ret = mt6379_get_online(chg, &online);
		if (ret)
			return ret;
		if (!online) {
			val->intval = POWER_SUPPLY_USB_TYPE_UNKNOWN;
			return 0;
		}
		ret = regmap_read(chg->regmap, MT6379_REG_BC12_STAT, &regval);
		if (ret)
			return ret;
		switch (regval & MT6379_PORT_STAT_MASK) {
		case 0x0c:
		case 0x0d:
			val->intval = POWER_SUPPLY_USB_TYPE_SDP;
			break;
		case 0x0e:
			val->intval = POWER_SUPPLY_USB_TYPE_CDP;
			break;
		case 0x0f:
			val->intval = POWER_SUPPLY_USB_TYPE_DCP;
			break;
		default:
			val->intval = POWER_SUPPLY_USB_TYPE_SDP;
			break;
		}
		return 0;

	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = mt6379_adc_read(chg, MT6379_ADC_CHGVIN, &adc_val);
		if (ret)
			return ret;
		if (adc_val == 0)
			mt6379_adc_read(chg, MT6379_ADC_PDVBUS, &adc_val);
		val->intval = adc_val * 1000;
		return 0;

	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = mt6379_adc_read(chg, MT6379_ADC_IBUS, &adc_val);
		if (ret)
			return ret;
		val->intval = adc_val * 1000;
		return 0;

	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		return mt6379_get_aicr_ua(chg, &val->intval);

	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		return mt6379_get_mivr_uv(chg, &val->intval);

	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		return mt6379_get_cc_ua(chg, &val->intval);

	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		return mt6379_get_cv_uv(chg, &val->intval);

	case POWER_SUPPLY_PROP_TEMP:
		ret = mt6379_adc_read(chg, MT6379_ADC_TEMPJC, &adc_val);
		if (ret)
			return ret;
		val->intval = (adc_val - 64) * 10;
		return 0;

	default:
		return -EINVAL;
	}
}

static int mt6379_usb_set_prop(struct power_supply *psy,
			       enum power_supply_property psp,
			       const union power_supply_propval *val)
{
	struct mt6379_charger *chg = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		return mt6379_set_aicr_ua(chg, val->intval);
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		return mt6379_set_mivr_uv(chg, val->intval);
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		return mt6379_set_cc_ua(chg, val->intval);
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		return mt6379_set_cv_uv(chg, val->intval);
	default:
		return -EINVAL;
	}
}

static int mt6379_usb_prop_is_writeable(struct power_supply *psy,
					enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		return 1;
	default:
		return 0;
	}
}

static const struct power_supply_desc mt6379_usb_desc = {
	.name			= "mt6379-usb",
	.type			= POWER_SUPPLY_TYPE_USB,
	.usb_types		= BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
				  BIT(POWER_SUPPLY_USB_TYPE_SDP) |
				  BIT(POWER_SUPPLY_USB_TYPE_DCP) |
				  BIT(POWER_SUPPLY_USB_TYPE_CDP),
	.properties		= mt6379_usb_props,
	.num_properties		= ARRAY_SIZE(mt6379_usb_props),
	.get_property		= mt6379_usb_get_prop,
	.set_property		= mt6379_usb_set_prop,
	.property_is_writeable	= mt6379_usb_prop_is_writeable,
};

/* ==================== Battery Power Supply ==================== */

static enum power_supply_property mt6379_bat_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_TEMP,
};

static int mt6379_bat_get_prop(struct power_supply *psy,
			       enum power_supply_property psp,
			       union power_supply_propval *val)
{
	struct mt6379_charger *chg = power_supply_get_drvdata(psy);
	int adc_val = 0, soc = 0, status = 0, ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		return mt6379_get_status(chg, &val->intval);

	case POWER_SUPPLY_PROP_PRESENT:
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = 1;
		return 0;

	case POWER_SUPPLY_PROP_HEALTH:
		ret = mt6379_adc_read(chg, MT6379_ADC_TEMPJC, &adc_val);
		if (!ret && (adc_val - 64) > 65)
			val->intval = POWER_SUPPLY_HEALTH_OVERHEAT;
		else
			val->intval = POWER_SUPPLY_HEALTH_GOOD;
		return 0;

	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;

	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = mt6379_adc_read(chg, MT6379_ADC_VBAT, &adc_val);
		if (ret)
			return ret;
		val->intval = adc_val * 1000;
		return 0;

	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		val->intval = (chg->boot_cv_mv > 0 ? chg->boot_cv_mv : 4460) * 1000;
		return 0;

	case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:
		val->intval = 3300000;
		return 0;

	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = mt6379_adc_read(chg, MT6379_ADC_IBAT, &adc_val);
		if (ret)
			return ret;
		ret = mt6379_get_status(chg, &status);
		if (!ret && status == POWER_SUPPLY_STATUS_DISCHARGING && adc_val > 0)
			val->intval = -adc_val * 1000;
		else
			val->intval = adc_val * 1000;
		return 0;

	case POWER_SUPPLY_PROP_CAPACITY:
		return mt6379_estimate_soc(chg, &val->intval);

	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		ret = mt6379_estimate_soc(chg, &soc);
		if (ret)
			return ret;
		if (soc >= 99)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_FULL;
		else if (soc >= 75)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_HIGH;
		else if (soc >= 20)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_NORMAL;
		else if (soc >= 5)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_LOW;
		else
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
		return 0;

	case POWER_SUPPLY_PROP_TEMP:
		ret = mt6379_adc_read(chg, MT6379_ADC_TEMPJC, &adc_val);
		if (ret)
			return ret;
		val->intval = (adc_val - 64) * 10;
		return 0;

	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc mt6379_bat_desc = {
	.name		= "mt6379-battery",
	.type		= POWER_SUPPLY_TYPE_BATTERY,
	.properties	= mt6379_bat_props,
	.num_properties	= ARRAY_SIZE(mt6379_bat_props),
	.get_property	= mt6379_bat_get_prop,
};

static char *mt6379_usb_supplied_to[] = {
	"mt6379-battery",
};

static void mt6379_charger_poll_work(struct work_struct *work)
{
	struct mt6379_charger *chg = container_of(work, struct mt6379_charger,
						  poll_work.work);
	int online = chg->last_online;
	int status = chg->last_status;
	int soc = chg->last_soc;

	mt6379_get_online(chg, &online);
	mt6379_get_status(chg, &status);
	mt6379_estimate_soc(chg, &soc);

	if (online != chg->last_online || status != chg->last_status ||
	    soc != chg->last_soc) {
		chg->last_online = online;
		chg->last_status = status;
		chg->last_soc = soc;
		power_supply_changed(chg->usb_psy);
		power_supply_changed(chg->bat_psy);
	}

	schedule_delayed_work(&chg->poll_work,
			      msecs_to_jiffies(MT6379_POLL_INTERVAL_MS));
}

static int mt6379_charger_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6379_charger *chg;
	struct power_supply_config usb_cfg = {};
	struct power_supply_config bat_cfg = {};
	int cv_uv = 0, vbat = 0, ibat = 0, vbus = 0, ibus = 0, vsys = 0;
	int tempjc = 0, ts = 0, soc = 0;
	u32 aicr_ua = 1500000, ichg_ua = 2000000;
	int ret;

	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = dev;
	chg->regmap = dev_get_regmap(dev->parent, NULL);
	if (!chg->regmap)
		return dev_err_probe(dev, -ENODEV, "Failed to get parent regmap\n");

	mutex_init(&chg->adc_lock);
	chg->smoothed_soc = -1;
	chg->last_online = -1;
	chg->last_status = -1;
	chg->last_soc = -1;

	/* Preserve bootloader CV as safe upper limit */
	ret = mt6379_get_cv_uv(chg, &cv_uv);
	if (!ret && cv_uv >= 3900000 && cv_uv <= 4600000)
		chg->boot_cv_mv = cv_uv / 1000;
	else
		chg->boot_cv_mv = 4460;

	of_property_read_u32(dev->of_node, "input-current-limit-microamp", &aicr_ua);
	of_property_read_u32(dev->of_node, "constant-charge-current-max-microamp", &ichg_ua);

	/*
	 * Disable charger WDT, ensure buck & charging are enabled, and raise
	 * AICR / ICHG from bootloader's 500 mA default so the device charges
	 * reliably under active display + GPU load. MIVR (4.4V) protects weak
	 * USB ports automatically.
	 */
	regmap_update_bits(chg->regmap, MT6379_REG_CHG_TOP1,
			   MT6379_F_HZ_MASK | MT6379_F_BUCK_EN_MASK |
			   MT6379_F_CHG_EN_MASK | MT6379_F_WDT_EN_MASK,
			   MT6379_F_BUCK_EN_MASK | MT6379_F_CHG_EN_MASK);

	mt6379_set_aicr_ua(chg, aicr_ua);
	mt6379_set_cc_ua(chg, ichg_ua);

	usb_cfg.drv_data = chg;
	usb_cfg.fwnode = dev_fwnode(dev);
	usb_cfg.supplied_to = mt6379_usb_supplied_to;
	usb_cfg.num_supplicants = ARRAY_SIZE(mt6379_usb_supplied_to);

	chg->usb_psy = devm_power_supply_register(dev, &mt6379_usb_desc, &usb_cfg);
	if (IS_ERR(chg->usb_psy))
		return dev_err_probe(dev, PTR_ERR(chg->usb_psy),
				     "Failed to register USB power supply\n");

	bat_cfg.drv_data = chg;
	chg->bat_psy = devm_power_supply_register(dev, &mt6379_bat_desc, &bat_cfg);
	if (IS_ERR(chg->bat_psy))
		return dev_err_probe(dev, PTR_ERR(chg->bat_psy),
				     "Failed to register battery power supply\n");

	platform_set_drvdata(pdev, chg);

	mt6379_adc_read(chg, MT6379_ADC_VBAT, &vbat);
	mt6379_adc_read(chg, MT6379_ADC_IBAT, &ibat);
	mt6379_adc_read(chg, MT6379_ADC_CHGVIN, &vbus);
	mt6379_adc_read(chg, MT6379_ADC_IBUS, &ibus);
	mt6379_adc_read(chg, MT6379_ADC_VSYS, &vsys);
	mt6379_adc_read(chg, MT6379_ADC_TEMPJC, &tempjc);
	mt6379_adc_read(chg, MT6379_ADC_TS, &ts);
	mt6379_estimate_soc(chg, &soc);

	dev_info(dev,
		 "MT6379 charger ready: VBAT=%dmV IBAT=%dmA VBUS=%dmV IBUS=%dmA VSYS=%dmV CV=%dmV Tjc=%dC TS=%d SOC=%d%%\n",
		 vbat, ibat, vbus, ibus, vsys, chg->boot_cv_mv,
		 tempjc - 64, ts, soc);

	INIT_DELAYED_WORK(&chg->poll_work, mt6379_charger_poll_work);
	schedule_delayed_work(&chg->poll_work,
			      msecs_to_jiffies(MT6379_POLL_INTERVAL_MS));

	return 0;
}

static void mt6379_charger_remove(struct platform_device *pdev)
{
	struct mt6379_charger *chg = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&chg->poll_work);
}

static const struct of_device_id mt6379_charger_of_match[] = {
	{ .compatible = "mediatek,mt6379-charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6379_charger_of_match);

static struct platform_driver mt6379_charger_driver = {
	.driver = {
		.name = "mt6379-charger",
		.of_match_table = mt6379_charger_of_match,
	},
	.probe = mt6379_charger_probe,
	.remove = mt6379_charger_remove,
};
module_platform_driver(mt6379_charger_driver);

MODULE_DESCRIPTION("MediaTek MT6379 Switching Charger and Fuel Gauge Driver");
MODULE_LICENSE("GPL");
