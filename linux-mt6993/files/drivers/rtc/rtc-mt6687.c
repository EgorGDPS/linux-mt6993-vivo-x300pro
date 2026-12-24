// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-time clock of the MediaTek MT6687 clock chip.
 *
 * The registers are 16 bits wide on a bus with 8-bit registers. Changes to the clock
 * domain need its clocks running and only take effect after a write to RTC_WRTGR.
 */
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/regmap.h>
#include <linux/rtc.h>

#define SCK_CKPDN_SET		0x515
#define SCK_CKPDN_CLR		0x516
#define SCK_RTC_CLOCKS		(BIT(4) | BIT(5))
#define SCK_INT_CON0		0x528
#define SCK_INT_STATUS0		0x534
#define SCK_INT_RTC		BIT(0)

#define RTC_BBPU		0x588
#define RTC_BBPU_KEY		0x4300
#define RTC_BBPU_CBUSY		BIT(6)
#define RTC_BBPU_RESET_AL	BIT(3)
#define RTC_BBPU_PWREN		BIT(0)
#define RTC_IRQ_STA		0x58a	/* cleared by reading */
#define RTC_IRQ_EN		0x58c
#define RTC_IRQ_AL		BIT(0)
#define RTC_AL_MASK		0x590
#define RTC_AL_MASK_DOW		BIT(4)
#define RTC_TC_SEC		0x592
#define RTC_AL_SEC		0x5a0
#define RTC_WRTGR		0x5c2

/* Year 0 is 1968: the chip needs a leap year there. */
#define RTC_YEAR_OFFSET		68

enum { SEC, MIN, HOUR, DOM, DOW, MONTH, YEAR, NUM_FIELDS };

static const u8 rtc_field_mask[NUM_FIELDS] = { 0x3f, 0x3f, 0x1f, 0x1f, 0x7, 0xf, 0x7f };

struct mt6687_rtc {
	struct regmap *regmap;
	struct rtc_device *rtc;
	int irq;
};

static int rtc_get(struct mt6687_rtc *r, unsigned int reg, u16 *val)
{
	__le16 raw;
	int ret = regmap_bulk_read(r->regmap, reg, &raw, 2);

	*val = ret ? 0 : le16_to_cpu(raw);
	return ret;
}

static int rtc_put(struct mt6687_rtc *r, unsigned int reg, u16 val)
{
	__le16 raw = cpu_to_le16(val);

	return regmap_bulk_write(r->regmap, reg, &raw, 2);
}

static int rtc_update(struct mt6687_rtc *r, unsigned int reg, u16 mask, u16 val)
{
	u16 old;
	int ret = rtc_get(r, reg, &old);

	return ret ?: rtc_put(r, reg, (old & ~mask) | val);
}

static void rtc_clocks(struct mt6687_rtc *r, bool on)
{
	regmap_write(r->regmap, on ? SCK_CKPDN_CLR : SCK_CKPDN_SET, SCK_RTC_CLOCKS);
	usleep_range(1000, 1200);
}

static int rtc_commit(struct mt6687_rtc *r)
{
	int ret = rtc_put(r, RTC_WRTGR, 1), tries;
	u16 val;

	for (tries = 0; !ret && tries < 1000; tries++) {
		ret = rtc_get(r, RTC_BBPU, &val);
		if (!ret && !(val & RTC_BBPU_CBUSY))
			return 0;
		udelay(10);
	}
	return ret ?: -ETIMEDOUT;
}

static int rtc_get_fields(struct mt6687_rtc *r, unsigned int reg, struct rtc_time *tm)
{
	u16 f[NUM_FIELDS];
	int i, ret;

	for (i = 0; i < NUM_FIELDS; i++) {
		ret = rtc_get(r, reg + 2 * i, &f[i]);
		if (ret)
			return ret;
		f[i] &= rtc_field_mask[i];
	}
	tm->tm_sec = f[SEC];
	tm->tm_min = f[MIN];
	tm->tm_hour = f[HOUR];
	tm->tm_mday = f[DOM];
	tm->tm_mon = f[MONTH] - 1;
	tm->tm_year = f[YEAR] + RTC_YEAR_OFFSET;
	return 0;
}

static int rtc_put_fields(struct mt6687_rtc *r, unsigned int reg, const struct rtc_time *tm)
{
	const u16 f[NUM_FIELDS] = {
		[SEC] = tm->tm_sec, [MIN] = tm->tm_min, [HOUR] = tm->tm_hour,
		[DOM] = tm->tm_mday, [MONTH] = tm->tm_mon + 1,
		[YEAR] = tm->tm_year - RTC_YEAR_OFFSET,
	};
	int i, ret;

	for (i = 0; i < NUM_FIELDS; i++) {
		if (i == DOW)
			continue;
		/* The alarm registers keep other settings in their upper bits. */
		ret = rtc_update(r, reg + 2 * i, rtc_field_mask[i], f[i]);
		if (ret)
			return ret;
	}
	return 0;
}

static int mt6687_read_time(struct device *dev, struct rtc_time *tm)
{
	struct mt6687_rtc *r = dev_get_drvdata(dev);
	int ret, tries;
	u16 sec;

	/* The time registers only advance while the clocks run. */
	rtc_clocks(r, true);
	/* Read again if a minute passed in between. */
	for (tries = 0; tries < 3; tries++) {
		ret = rtc_get_fields(r, RTC_TC_SEC, tm);
		if (!ret)
			ret = rtc_get(r, RTC_TC_SEC, &sec);
		if (ret || (sec & rtc_field_mask[SEC]) >= tm->tm_sec)
			break;
		ret = -EIO;
	}
	rtc_clocks(r, false);
	return ret;
}

static int mt6687_set_time(struct device *dev, struct rtc_time *tm)
{
	struct mt6687_rtc *r = dev_get_drvdata(dev);
	int ret;

	rtc_clocks(r, true);
	ret = rtc_put_fields(r, RTC_TC_SEC, tm);
	if (!ret)
		ret = rtc_commit(r);
	rtc_clocks(r, false);
	return ret;
}

static int mt6687_read_alarm(struct device *dev, struct rtc_wkalrm *alm)
{
	struct mt6687_rtc *r = dev_get_drvdata(dev);
	u16 en;
	int ret;

	ret = rtc_get(r, RTC_IRQ_EN, &en);
	if (ret)
		return ret;
	alm->enabled = !!(en & RTC_IRQ_AL);
	alm->pending = 0;
	return rtc_get_fields(r, RTC_AL_SEC, &alm->time);
}

static int mt6687_alarm_irq_enable(struct device *dev, unsigned int on)
{
	struct mt6687_rtc *r = dev_get_drvdata(dev);
	int ret;

	rtc_clocks(r, true);
	ret = rtc_update(r, RTC_IRQ_EN, RTC_IRQ_AL, on ? RTC_IRQ_AL : 0);
	if (!ret)
		ret = rtc_commit(r);
	rtc_clocks(r, false);
	return ret;
}

static int mt6687_set_alarm(struct device *dev, struct rtc_wkalrm *alm)
{
	struct mt6687_rtc *r = dev_get_drvdata(dev);
	int ret;

	if (!alm->enabled)
		return mt6687_alarm_irq_enable(dev, 0);

	rtc_clocks(r, true);
	ret = rtc_put_fields(r, RTC_AL_SEC, &alm->time);
	if (!ret)
		ret = rtc_put(r, RTC_AL_MASK, RTC_AL_MASK_DOW);
	if (!ret)
		ret = rtc_update(r, RTC_IRQ_EN, RTC_IRQ_AL, RTC_IRQ_AL);
	if (!ret)
		ret = rtc_commit(r);
	rtc_clocks(r, false);
	return ret;
}

static irqreturn_t mt6687_rtc_irq(int irq, void *data)
{
	struct mt6687_rtc *r = data;
	unsigned int top = 0;
	u16 sta = 0;

	rtc_lock(r->rtc);
	rtc_clocks(r, true);
	rtc_get(r, RTC_IRQ_STA, &sta);
	regmap_read(r->regmap, SCK_INT_STATUS0, &top);
	regmap_write(r->regmap, SCK_INT_STATUS0, top);
	if (sta & RTC_IRQ_AL) {
		rtc_update(r, RTC_IRQ_EN, RTC_IRQ_AL, 0);
		rtc_put(r, RTC_BBPU, RTC_BBPU_KEY | RTC_BBPU_PWREN | RTC_BBPU_RESET_AL);
		rtc_commit(r);
	}
	rtc_clocks(r, false);
	rtc_unlock(r->rtc);

	if (!(sta & RTC_IRQ_AL))
		return top ? IRQ_HANDLED : IRQ_NONE;
	rtc_update_irq(r->rtc, 1, RTC_IRQF | RTC_AF);
	return IRQ_HANDLED;
}

static const struct rtc_class_ops mt6687_rtc_ops = {
	.read_time = mt6687_read_time,
	.set_time = mt6687_set_time,
	.read_alarm = mt6687_read_alarm,
	.set_alarm = mt6687_set_alarm,
	.alarm_irq_enable = mt6687_alarm_irq_enable,
};

static int mt6687_rtc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6687_rtc *r;
	int ret;

	r = devm_kzalloc(dev, sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	r->regmap = dev_get_regmap(dev->parent, NULL);
	if (!r->regmap)
		return -ENODEV;
	platform_set_drvdata(pdev, r);

	r->rtc = devm_rtc_allocate_device(dev);
	if (IS_ERR(r->rtc))
		return PTR_ERR(r->rtc);
	r->rtc->ops = &mt6687_rtc_ops;
	r->rtc->range_min = mktime64(1900 + RTC_YEAR_OFFSET, 1, 1, 0, 0, 0);
	r->rtc->range_max = mktime64(1900 + RTC_YEAR_OFFSET + 127, 12, 31, 23, 59, 59);

	r->irq = platform_get_irq_optional(pdev, 0);
	if (r->irq == -EPROBE_DEFER)
		return r->irq;
	if (r->irq > 0) {
		ret = devm_request_threaded_irq(dev, r->irq, NULL, mt6687_rtc_irq,
						IRQF_ONESHOT, "mt6687-rtc", r);
		if (ret)
			return dev_err_probe(dev, ret, "interrupt\n");
		regmap_set_bits(r->regmap, SCK_INT_CON0, SCK_INT_RTC);
		device_init_wakeup(dev, true);
		ret = devm_pm_set_wake_irq(dev, r->irq);
		if (ret)
			dev_warn(dev, "can't wake the system: %d\n", ret);
	} else {
		clear_bit(RTC_FEATURE_ALARM, r->rtc->features);
	}

	return devm_rtc_register_device(r->rtc);
}

static const struct of_device_id mt6687_rtc_match[] = {
	{ .compatible = "mediatek,mt6687-rtc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6687_rtc_match);

static struct platform_driver mt6687_rtc_driver = {
	.probe = mt6687_rtc_probe,
	.driver = {
		.name = "mt6687-rtc",
		.of_match_table = mt6687_rtc_match,
	},
};
module_platform_driver(mt6687_rtc_driver);

MODULE_DESCRIPTION("MediaTek MT6687 real-time clock");
MODULE_LICENSE("GPL");
