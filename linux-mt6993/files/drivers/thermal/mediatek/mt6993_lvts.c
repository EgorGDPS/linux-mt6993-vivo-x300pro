// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6993 (Dimensity 9500) temperature sensors.
 *
 * The bootloader and the CPU power firmware calibrate and start the sensors and
 * arm the hardware reset for overheating. This driver only reads the results.
 * Each thermal sensor is the hottest of a group, such as the four small cores.
 */
#include <linux/io.h>
#include <linux/math64.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/thermal.h>

#define LVTS_MSR(ctrl, i)	((ctrl) * 0x100 + 0x90 + (i) * 4)
#define LVTS_RAW		GENMASK(15, 0)
#define LVTS_COEFF		391460
/*
 * Calibration temperature in half degrees. It is in fuses that only the bootloader
 * can read; this is the value it reports, and the vendor driver's default.
 */
#define LVTS_GOLDEN		60
#define LVTS_OFFSET		(LVTS_GOLDEN * 500 - LVTS_COEFF)

enum { LVTS_AP, LVTS_MCU, LVTS_NUM_BASES };

/* One bit per sensor, four sensors per controller. */
static const struct lvts_group {
	u8 base;
	u16 sensors;
} lvts_groups[] = {
	{ LVTS_MCU, 0x00f0 },	/* small cores */
	{ LVTS_MCU, 0x0f0c },	/* middle cores */
	{ LVTS_MCU, 0xc000 },	/* big core */
	{ LVTS_MCU, 0x3003 },	/* shared cache and CME */
	{ LVTS_AP,  0x03ff },	/* rest of the chip */
};

struct lvts {
	void __iomem *base[LVTS_NUM_BASES];
};

struct lvts_sensor {
	struct lvts *lvts;
	const struct lvts_group *group;
};

static int lvts_get_temp(struct thermal_zone_device *tz, int *temp)
{
	struct lvts_sensor *s = thermal_zone_device_priv(tz);
	unsigned long sensors = s->group->sensors;
	int bit, max = INT_MIN;

	for_each_set_bit(bit, &sensors, 16) {
		u32 raw = readl_relaxed(s->lvts->base[s->group->base] +
					LVTS_MSR(bit / 4, bit % 4)) & LVTS_RAW;

		if (raw)
			max = max(max, (int)div_u64((u64)LVTS_COEFF << 14, raw) +
				       LVTS_OFFSET);
	}
	if (max == INT_MIN)
		return -EAGAIN;
	*temp = max;
	return 0;
}

static const struct thermal_zone_device_ops lvts_ops = {
	.get_temp = lvts_get_temp,
};

static int lvts_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct lvts *lvts;
	int i;

	lvts = devm_kzalloc(dev, sizeof(*lvts), GFP_KERNEL);
	if (!lvts)
		return -ENOMEM;

	for (i = 0; i < LVTS_NUM_BASES; i++) {
		lvts->base[i] = devm_platform_ioremap_resource(pdev, i);
		if (IS_ERR(lvts->base[i]))
			return PTR_ERR(lvts->base[i]);
	}

	for (i = 0; i < ARRAY_SIZE(lvts_groups); i++) {
		struct thermal_zone_device *tz;
		struct lvts_sensor *s;

		s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
		if (!s)
			return -ENOMEM;
		s->lvts = lvts;
		s->group = &lvts_groups[i];
		tz = devm_thermal_of_zone_register(dev, i, s, &lvts_ops);
		if (IS_ERR(tz) && PTR_ERR(tz) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(tz), "zone %d\n", i);
	}
	return 0;
}

static const struct of_device_id lvts_match[] = {
	{ .compatible = "mediatek,mt6993-lvts" },
	{ }
};
MODULE_DEVICE_TABLE(of, lvts_match);

static struct platform_driver lvts_driver = {
	.probe = lvts_probe,
	.driver = {
		.name = "mt6993-lvts",
		.of_match_table = lvts_match,
	},
};
module_platform_driver(lvts_driver);

MODULE_DESCRIPTION("MediaTek MT6993 temperature sensors");
MODULE_LICENSE("GPL");
