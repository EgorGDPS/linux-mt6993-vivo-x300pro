// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6379 Switching Charger & Battery Fuel Gauge Driver
 *
 * Exposes both USB charger (mt6379-usb) and battery (mt6379-battery)
 * power_supply devices using the parent MT6379 SPMI regmap and internal
 * one-shot ADC.
 */

#include "pd2502-tcpm.h"
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/thermal.h>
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

#define MT6379_POLL_INTERVAL_MS		1000
#define MT6379_CV_LIMIT_MV		4500
#define MT6379_VBAT_LIMIT_MV		4520
#define MT6379_TJC_LIMIT_C		65

/* PD2502 SH366101 external thermistor, in tenths of a kelvin. */
#define SH366101_ADDR			0x55
#define SH366101_TEMP_EX		0x02
#define PD2502_TJC_LIMIT_C		80
#define PD2502_CELL_COLD_DECIC		50
#define PD2502_CELL_HOT_DECIC		450

struct mt6379_ocv_point {
	int ocv_mv;
	int soc;
};

/*
 * BB20 (1ICP6/67/80, 3.77 V nominal, 4.52 V limited charge, 6510 mAh Si-C)
 * OCV-to-SOC table (25C).
 */
static const struct mt6379_ocv_point mt6379_ocv_table[] = {
	{ 4480, 100 },
	{ 4415,  95 },
	{ 4350,  90 },
	{ 4290,  85 },
	{ 4230,  80 },
	{ 4170,  75 },
	{ 4110,  70 },
	{ 4050,  65 },
	{ 3990,  60 },
	{ 3930,  55 },
	{ 3870,  50 },
	{ 3825,  45 },
	{ 3790,  40 },
	{ 3760,  35 },
	{ 3730,  30 },
	{ 3700,  25 },
	{ 3670,  20 },
	{ 3620,  15 },
	{ 3560,  10 },
	{ 3440,   5 },
	{ 3250,   0 },
};

struct mt6379_charger {
	struct device *dev;
	struct regmap *regmap;
	struct mutex adc_lock;
	struct i2c_client *cell_therm;
	struct power_supply *usb_psy;
	struct power_supply *bat_psy;
	struct delayed_work poll_work;

	bool cc_control;
	bool configured;	/* Charger setup applied; charging may start. */
	bool tcpm_owner;
	struct mutex policy_lock;
	struct delayed_work cc_work;
	int input_ua;
	int candidate_ua;
	unsigned long stable_at;
	int boot_cv_mv;
	int health;		/* First fault is latched for this driver lifetime. */
	int smoothed_soc;	/* Filtered SOC (0..100), -1 if uninitialized */
	int ocv_avg_mv;		/* IIR-filtered OCV to reject transient voltage sag */
	unsigned long last_soc_jiffies;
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
	int max_mv = chg->boot_cv_mv;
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

	if (chg->ocv_avg_mv <= 0)
		chg->ocv_avg_mv = ocv_mv;
	else
		chg->ocv_avg_mv = (chg->ocv_avg_mv * 7 + ocv_mv + 4) / 8;

	raw_soc = mt6379_ocv_to_soc(chg->ocv_avg_mv);

	if (chg->smoothed_soc < 0) {
		chg->smoothed_soc = raw_soc;
		chg->last_soc_jiffies = jiffies;
	} else if (time_after_eq(jiffies, chg->last_soc_jiffies + 10 * HZ)) {
		int diff = raw_soc - chg->smoothed_soc;

		if (status == POWER_SUPPLY_STATUS_CHARGING) {
			if (diff >= 2)
				chg->smoothed_soc++;
			else if (diff <= -4)
				chg->smoothed_soc--;
		} else if (status == POWER_SUPPLY_STATUS_DISCHARGING) {
			if (diff <= -2)
				chg->smoothed_soc--;
		} else {
			if (diff >= 2)
				chg->smoothed_soc++;
			else if (diff <= -2)
				chg->smoothed_soc--;
		}
		chg->last_soc_jiffies = jiffies;
	}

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
		if (chg->cc_control)
			return -EBUSY;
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

static int mt6379_init_cell_therm(struct mt6379_charger *chg)
{
#if IS_REACHABLE(CONFIG_I2C)
	struct device_node *bus;
	struct i2c_adapter *adapter;
	struct i2c_client *client;
#endif

	if (!device_property_present(chg->dev, "vivo,sh366101-temp-bus"))
		return 0;

#if IS_REACHABLE(CONFIG_I2C)
	bus = of_parse_phandle(chg->dev->of_node, "vivo,sh366101-temp-bus", 0);
	if (!bus)
		return -EINVAL;

	adapter = of_get_i2c_adapter_by_node(bus);
	of_node_put(bus);
	if (!adapter)
		return -EPROBE_DEFER;

	client = devm_i2c_new_dummy_device(chg->dev, adapter, SH366101_ADDR);
	i2c_put_adapter(adapter);
	if (IS_ERR(client))
		return PTR_ERR(client);

	chg->cell_therm = client;
	return 0;
#else
	return -EOPNOTSUPP;
#endif
}

static int mt6379_cell_temp(struct mt6379_charger *chg, int *decic)
{
#if IS_REACHABLE(CONFIG_I2C)
	int raw, attempt;

	/* GPIO I2C can NACK or bit-flip a transient word during bus activity.
	 * Retry twice on transport errors or implausible words (outside -40..100 C);
	 * never substitute a cached temperature. Stop on persistent fault.
	 */
	for (attempt = 0; attempt < 3; attempt++) {
		raw = i2c_smbus_read_word_data(chg->cell_therm, SH366101_TEMP_EX);
		if (raw >= 2331 && raw <= 3731)
			break;
		if (raw < 0 && raw != -ENXIO && raw != -EREMOTEIO &&
		    raw != -EAGAIN && raw != -EIO)
			break;
		if (attempt < 2)
			usleep_range(2000, 2500);
	}
	if (raw < 2331 || raw > 3731) {
		dev_err_ratelimited(chg->dev, "Invalid thermistor response %d\n", raw);
		return raw < 0 ? raw : -ENODATA;
	}
	if (attempt)
		dev_warn_ratelimited(chg->dev, "Thermistor read recovered after %d retries\n",
				     attempt);

	*decic = raw - 2731;
	return 0;
#else
	return -EOPNOTSUPP;
#endif
}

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
		val->intval = READ_ONCE(chg->health);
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
		val->intval = chg->boot_cv_mv * 1000;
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
		if (chg->cell_therm)
			return mt6379_cell_temp(chg, &val->intval);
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

/*
 * Leave the input power path alone when inhibiting battery charging. Early in
 * a boot without a charger the first change of CHG_EN can fail while the next
 * one works, so retry before reporting an error.
 */
static int mt6379_charge_enable(struct mt6379_charger *chg, bool enable)
{
	unsigned int top1 = 0;
	int tries, ret;

	for (tries = 0; tries < 5; tries++) {
		if (tries)
			msleep(50);

		ret = regmap_update_bits(chg->regmap, MT6379_REG_CHG_TOP1,
					 MT6379_F_CHG_EN_MASK,
					 enable ? MT6379_F_CHG_EN_MASK : 0);
		if (!ret)
			ret = regmap_read(chg->regmap, MT6379_REG_CHG_TOP1, &top1);
		if (!ret && !!(top1 & MT6379_F_CHG_EN_MASK) != enable)
			ret = -EIO;
		if (!ret)
			return 0;

		dev_warn_ratelimited(chg->dev,
				     "CHG_EN=%d not applied (%d), TOP1=%#04x, try %d\n",
				     enable, ret, top1, tries + 1);
	}

	return ret;
}

static int mt6379_check_limits(struct mt6379_charger *chg)
{
	unsigned int state;
	int vbat, raw, cv_uv;
	int tjc_limit = chg->cell_therm ? PD2502_TJC_LIMIT_C : MT6379_TJC_LIMIT_C;

	if (mt6379_adc_read(chg, MT6379_ADC_VBAT, &vbat) || vbat <= 0) {
		dev_err(chg->dev, "Guard failed at battery ADC\n");
		return POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
	}
	if (vbat >= MT6379_VBAT_LIMIT_MV)
		return POWER_SUPPLY_HEALTH_OVERVOLTAGE;

	if (mt6379_get_cv_uv(chg, &cv_uv) || cv_uv > chg->boot_cv_mv * 1000) {
		dev_err(chg->dev, "Guard failed at CV readback\n");
		return POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
	}

	/* Keep the charger die limit independent of the pack sensor. */
	if (mt6379_adc_read(chg, MT6379_ADC_TEMPJC, &raw) || raw <= 0) {
		dev_err(chg->dev, "Guard failed at PMIC ADC\n");
		return POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
	}
	if (raw - 64 >= tjc_limit)
		return POWER_SUPPLY_HEALTH_OVERHEAT;

	if (chg->cell_therm) {
		int cell_decic;

		if (mt6379_cell_temp(chg, &cell_decic)) {
			dev_err(chg->dev, "Guard failed at battery thermistor\n");
			return POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
		}
		if (cell_decic <= PD2502_CELL_COLD_DECIC)
			return POWER_SUPPLY_HEALTH_COLD;
		if (cell_decic >= PD2502_CELL_HOT_DECIC)
			return POWER_SUPPLY_HEALTH_OVERHEAT;
	}

#ifdef CONFIG_THERMAL_EMULATION
	/* A simulated high reading may trip the guard, never mask real heat. */
	if (chg->bat_psy->tzd) {
		int temp_mc;

		if (thermal_zone_get_temp(chg->bat_psy->tzd, &temp_mc)) {
			dev_err(chg->dev, "Guard failed at thermal zone\n");
			return POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
		}
		if (chg->cell_therm && temp_mc <= PD2502_CELL_COLD_DECIC * 100)
			return POWER_SUPPLY_HEALTH_COLD;
		if (temp_mc >= (chg->cell_therm ? PD2502_CELL_HOT_DECIC * 100 :
						MT6379_TJC_LIMIT_C * 1000))
			return POWER_SUPPLY_HEALTH_OVERHEAT;
	}
#endif

	if (regmap_read(chg->regmap, MT6379_REG_CHG_STAT, &state) ||
	    (state & MT6379_IC_STAT_MASK) == MT6379_IC_STAT_FAULT) {
		dev_err(chg->dev, "Guard failed at charger state\n");
		return POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
	}

	return POWER_SUPPLY_HEALTH_GOOD;
}

/* Only probe and resume may start charging. Retry failed stops every poll. */
static int mt6379_guard_charge(struct mt6379_charger *chg, bool start)
{
	int health = chg->health;
	int ret;

	if (health == POWER_SUPPLY_HEALTH_UNKNOWN || health == POWER_SUPPLY_HEALTH_GOOD) {
		health = mt6379_check_limits(chg);
		if (health == POWER_SUPPLY_HEALTH_GOOD && start &&
		    mt6379_charge_enable(chg, true))
			health = POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
		WRITE_ONCE(chg->health, health);
		if (health == POWER_SUPPLY_HEALTH_GOOD)
			return 0;

		dev_err(chg->dev, "Charging inhibited, latched health=%d\n", health);
	}

	ret = mt6379_charge_enable(chg, false);
	if (ret)
		dev_err_ratelimited(chg->dev, "Cannot verify charging stopped: %d\n", ret);
	return ret;
}

/* Vivo's MT6379 maps TCPCI ROLE_CTRL..CC_STATUS to SPMI page 4. */
static int pd2502_source_limit(u8 role, u8 cc)
{
	/* Fixed Rd on both pins, sink termination, exactly one active CC. */
	if (role != 0x0a)
		return 500000;
	switch (cc) {
	case 0x13:
	case 0x1c:
		return 3000000;
	case 0x12:
	case 0x18:
		return 1500000;
	default:
		return 500000;
	}
}

static int pd2502_set_limit(struct mt6379_charger *chg, int ua)
{
	int actual, ret;

	ret = mt6379_set_aicr_ua(chg, ua);
	if (!ret)
		ret = mt6379_get_aicr_ua(chg, &actual);
	if (ret || actual != ua) {
		chg->input_ua = 0;
		WRITE_ONCE(chg->health, POWER_SUPPLY_HEALTH_UNSPEC_FAILURE);
		mt6379_charge_enable(chg, false);
		return ret ?: -EIO;
	}
	chg->input_ua = ua;
	return 0;
}

static void pd2502_cc_work(struct work_struct *work)
{
	struct mt6379_charger *chg = container_of(to_delayed_work(work),
						 struct mt6379_charger, cc_work);
	int ua = 500000, online, mv;
	u8 regs[4];

	if (READ_ONCE(chg->health) == POWER_SUPPLY_HEALTH_GOOD &&
	    !mt6379_get_online(chg, &online) && online &&
	    !regmap_bulk_read(chg->regmap, 0x41a, regs, sizeof(regs)))
		ua = pd2502_source_limit(regs[0], regs[3]);

	/* Require stable advertisement and 5 V before increasing the limit. */
	if (ua != chg->candidate_ua) {
		chg->candidate_ua = ua;
		chg->stable_at = jiffies + msecs_to_jiffies(500);
	}
	if (ua > chg->input_ua && chg->input_ua) {
		if (time_before(jiffies, chg->stable_at))
			goto rearm;
		if (mt6379_adc_read(chg, MT6379_ADC_CHGVIN, &mv) ||
		    mv < 4750 || mv > 5250 ||
		    regmap_bulk_read(chg->regmap, 0x41a, regs, sizeof(regs)) ||
		    pd2502_source_limit(regs[0], regs[3]) != ua ||
		    READ_ONCE(chg->health) != POWER_SUPPLY_HEALTH_GOOD) {
			chg->candidate_ua = 0;
			ua = 500000;
		}
	}
	if (chg->input_ua != ua) {
		if (pd2502_set_limit(chg, ua))
			dev_err_ratelimited(chg->dev, "Input limit verification failed\n");
		power_supply_changed(chg->usb_psy);
	}
rearm:
	queue_delayed_work(system_highpri_wq, &chg->cc_work,
			   msecs_to_jiffies(chg->input_ua == 500000 ? 250 : 12));
}

static void pd2502_stop_cc(struct mt6379_charger *chg)
{
	if (!chg->cc_control)
		return;
	cancel_delayed_work_sync(&chg->cc_work);
	chg->candidate_ua = 0;
	pd2502_set_limit(chg, 500000);
}

/* Single PD2502 sink. The legacy CC worker remains the fallback. */
int pd2502_tcpm_claim(struct power_supply *usb)
{
	struct mt6379_charger *chg;
	int ret;

	if (usb->desc != &mt6379_usb_desc)
		return -ENODEV;
	chg = power_supply_get_drvdata(usb);
	if (!chg->cc_control || !platform_get_drvdata(to_platform_device(chg->dev)))
		return -EPROBE_DEFER;
	mutex_lock(&chg->policy_lock);
	if (chg->tcpm_owner || READ_ONCE(chg->health) != POWER_SUPPLY_HEALTH_GOOD) {
		ret = -EBUSY;
		goto out;
	}
	cancel_delayed_work_sync(&chg->cc_work);
	ret = pd2502_set_limit(chg, 100000);
	if (!ret)
		chg->tcpm_owner = true;
	else
		queue_delayed_work(system_highpri_wq, &chg->cc_work, 0);
out:
	mutex_unlock(&chg->policy_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(pd2502_tcpm_claim);

int pd2502_tcpm_limit(struct power_supply *usb, int ua)
{
	struct mt6379_charger *chg;
	int ret;

	if (usb->desc != &mt6379_usb_desc || ua < 100000 || ua > 2000000 ||
	    ua % 25000)
		return -EINVAL;
	chg = power_supply_get_drvdata(usb);
	mutex_lock(&chg->policy_lock);
	if (!chg->tcpm_owner)
		ret = -EBUSY;
	else if (ua > 100000 && READ_ONCE(chg->health) != POWER_SUPPLY_HEALTH_GOOD)
		ret = -EPERM;
	else
		ret = pd2502_set_limit(chg, ua);
	mutex_unlock(&chg->policy_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(pd2502_tcpm_limit);

void pd2502_tcpm_release(struct power_supply *usb)
{
	struct mt6379_charger *chg;

	if (usb->desc != &mt6379_usb_desc)
		return;
	chg = power_supply_get_drvdata(usb);
	mutex_lock(&chg->policy_lock);
	if (chg->tcpm_owner) {
		chg->tcpm_owner = false;
		chg->candidate_ua = 0;
		pd2502_set_limit(chg, 500000);
		queue_delayed_work(system_highpri_wq, &chg->cc_work, 0);
	}
	mutex_unlock(&chg->policy_lock);
}
EXPORT_SYMBOL_GPL(pd2502_tcpm_release);

/* Charger setup. Keeps charging off while configuring; safe to repeat. */
static int mt6379_configure(struct mt6379_charger *chg)
{
	u32 aicr_ua = 1500000, ichg_ua = 2000000;
	const char *step;
	int cv_uv = 0;
	int ret;

	step = "inhibit charging";
	ret = mt6379_charge_enable(chg, false);
	if (ret)
		goto err;

	step = "read CV";
	ret = mt6379_get_cv_uv(chg, &cv_uv);
	if (ret)
		goto err;

	chg->boot_cv_mv = min(cv_uv / 1000, MT6379_CV_LIMIT_MV);
	if (cv_uv > chg->boot_cv_mv * 1000) {
		step = "cap CV";
		ret = mt6379_set_cv_uv(chg, chg->boot_cv_mv * 1000);
		if (ret)
			goto err;
	}

	of_property_read_u32(chg->dev->of_node, "input-current-limit-microamp",
			     &aicr_ua);
	of_property_read_u32(chg->dev->of_node,
			     "constant-charge-current-max-microamp", &ichg_ua);

	step = "configure input path";
	ret = regmap_update_bits(chg->regmap, MT6379_REG_CHG_TOP1,
				 MT6379_F_HZ_MASK | MT6379_F_BUCK_EN_MASK,
				 MT6379_F_BUCK_EN_MASK);
	if (ret)
		goto err;

	step = "set input current limit";
	if (chg->cc_control)
		ret = pd2502_set_limit(chg, 500000);
	else
		ret = mt6379_set_aicr_ua(chg, aicr_ua);
	if (ret)
		goto err;

	step = "set charging current";
	ret = mt6379_set_cc_ua(chg, ichg_ua);
	if (ret)
		goto err;

	return 0;
err:
	dev_warn_ratelimited(chg->dev, "Cannot %s: %d\n", step, ret);
	return ret;
}

static void mt6379_log_state(struct mt6379_charger *chg, const char *when)
{
	unsigned int stat0 = 0, top1 = 0;
	int r0 = regmap_read(chg->regmap, MT6379_REG_CHG_STAT0, &stat0);
	int r1 = regmap_read(chg->regmap, MT6379_REG_CHG_TOP1, &top1);

	dev_warn(chg->dev, "%s: STAT0=%#04x (%d) TOP1=%#04x (%d)\n",
		 when, stat0, r0, top1, r1);
}

static void mt6379_charger_poll_work(struct work_struct *work)
{
	struct mt6379_charger *chg = container_of(work, struct mt6379_charger,
						  poll_work.work);
	int online = chg->last_online;
	int status = chg->last_status;
	int soc = chg->last_soc;
	int health = chg->health;
	bool start = false;

	if (!chg->configured && !mt6379_configure(chg)) {
		chg->configured = true;
		start = true;
		mt6379_log_state(chg, "Charger configured after retrying");
		if (chg->cc_control && !chg->tcpm_owner)
			queue_delayed_work(system_highpri_wq, &chg->cc_work, 0);
	}

	mt6379_guard_charge(chg, start);
	mt6379_get_online(chg, &online);
	mt6379_get_status(chg, &status);
	mt6379_estimate_soc(chg, &soc);

	if (health != chg->health || online != chg->last_online ||
	    status != chg->last_status ||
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
	int vbat = 0, ibat = 0, vbus = 0, ibus = 0, vsys = 0;
	int tempjc = 0, ts = 0, soc = 0;
	u32 aicr_ua = 1500000;
	int tries, ret;

	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = dev;
	chg->regmap = dev_get_regmap(dev->parent, NULL);
	if (!chg->regmap)
		return dev_err_probe(dev, -ENODEV, "Failed to get parent regmap\n");

	mutex_init(&chg->adc_lock);
	mutex_init(&chg->policy_lock);
	chg->smoothed_soc = -1;
	chg->last_online = -1;
	chg->last_status = -1;
	chg->last_soc = -1;

	ret = mt6379_init_cell_therm(chg);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot attach cell thermistor\n");

	/* Upper bound until mt6379_configure() reads the real value. */
	chg->boot_cv_mv = MT6379_CV_LIMIT_MV;

	of_property_read_u32(dev->of_node, "input-current-limit-microamp", &aicr_ua);
	chg->cc_control = of_machine_is_compatible("vivo,pd2502") &&
			  chg->cell_therm && aicr_ua == 1500000;
	if (chg->cc_control)
		INIT_DELAYED_WORK(&chg->cc_work, pd2502_cc_work);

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

	/*
	 * A boot without a charger can fail the setup writes. That must not
	 * fail the probe: it would hide the battery and leave charging with no
	 * guard at all. Retry here, then from the poll work.
	 */
	for (tries = 0; tries < 5; tries++) {
		ret = mt6379_configure(chg);
		if (!ret)
			break;
		msleep(50);
	}
	chg->configured = !ret;
	if (tries)
		mt6379_log_state(chg, ret ? "Charger setup deferred" :
					    "Charger setup needed retries");

	platform_set_drvdata(pdev, chg);
	mt6379_guard_charge(chg, chg->configured);
	if (chg->configured && chg->cc_control && !chg->tcpm_owner)
		queue_delayed_work(system_highpri_wq, &chg->cc_work, 0);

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

static int mt6379_charger_suspend(struct device *dev)
{
	struct mt6379_charger *chg = dev_get_drvdata(dev);
	int ret;

	cancel_delayed_work_sync(&chg->poll_work);
	pd2502_stop_cc(chg);
	ret = mt6379_charge_enable(chg, false);
	if (ret) {
		WRITE_ONCE(chg->health, POWER_SUPPLY_HEALTH_UNSPEC_FAILURE);
		schedule_delayed_work(&chg->poll_work, 0);
	}
	return ret;
}

static int mt6379_charger_resume(struct device *dev)
{
	struct mt6379_charger *chg = dev_get_drvdata(dev);

	mt6379_guard_charge(chg, chg->configured);
	if (chg->configured && chg->cc_control && !chg->tcpm_owner)
		queue_delayed_work(system_highpri_wq, &chg->cc_work, 0);
	schedule_delayed_work(&chg->poll_work, 0);
	power_supply_changed(chg->bat_psy);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(mt6379_charger_pm, mt6379_charger_suspend,
				mt6379_charger_resume);

static void mt6379_charger_remove(struct platform_device *pdev)
{
	struct mt6379_charger *chg = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&chg->poll_work);
	pd2502_stop_cc(chg);
	if (mt6379_charge_enable(chg, false))
		dev_err(chg->dev, "Cannot verify charging stopped at shutdown\n");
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
		.pm = pm_sleep_ptr(&mt6379_charger_pm),
	},
	.probe = mt6379_charger_probe,
	.remove = mt6379_charger_remove,
	.shutdown = mt6379_charger_remove,
};
module_platform_driver(mt6379_charger_driver);

MODULE_DESCRIPTION("MediaTek MT6379 Switching Charger and Fuel Gauge Driver");
MODULE_LICENSE("GPL");
