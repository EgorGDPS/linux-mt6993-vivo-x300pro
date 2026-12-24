/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Battery gauge for PD2502 from the MT6379 ADC alone. The hardware gauge is
 * neither read nor written.
 *
 * Charge current is measured and counted. Nothing measures discharge current,
 * so it is calculated from the voltage sag below the open-circuit curve. That
 * also pulls a wrong charge estimate back towards the curve by itself.
 */
#ifndef MT6379_GAUGE_H
#define MT6379_GAUGE_H

#define GAUGE_FCC_MAH		6510
#define GAUGE_FULL		((long long)GAUGE_FCC_MAH * 3600000)	/* mA * ms */
#define GAUGE_BOOT_LOAD_MA	600	/* screen on, starting up */
#define GAUGE_RESTORE_MAH	650	/* 10 % */
#define GAUGE_MAX_LOAD_MA	5000
#define GAUGE_STEP_MS		10000	/* at most 1 % per 10 s on screen */
#define GAUGE_SLEEP_MS		60000

struct mt6379_gauge {
	long long q;		/* charge in the battery, mA * ms */
	int load_ma;		/* smoothed discharge current */
	int ibat_ma;		/* last battery current, negative when discharging */
	int ocv_mv;		/* voltage without the resistance part */
	int percent;		/* shown value, -1 before the first update */
	int step_ms;
};

/* BB20 open-circuit voltage at room temperature, every 5 % from 0 to 100. */
static const short gauge_ocv[21] = {
	3400, 3686, 3696, 3728, 3752, 3775, 3795, 3811, 3830, 3854, 3884,
	3934, 3990, 4037, 4089, 4144, 4203, 4264, 4323, 4376, 4438,
};

/* Pack and path: 50 mOhm measured at about 26 C, rising in the cold. */
static inline int gauge_mohm(int decic)
{
	if (decic >= 260)
		return 50;
	if (decic >= 160)
		return 50 + (260 - decic) * 15 / 100;
	if (decic >= -70)
		return 65 + (160 - decic) * 85 / 230;
	return 150;
}

static inline int gauge_q_to_mv(long long q)
{
	int bp = (int)(q / (GAUGE_FULL / 10000)), i;

	if (bp <= 0)
		return gauge_ocv[0];
	if (bp >= 10000)
		return gauge_ocv[20];
	i = bp / 500;
	return gauge_ocv[i] + (gauge_ocv[i + 1] - gauge_ocv[i]) * (bp % 500) / 500;
}

static inline long long gauge_mv_to_q(int mv)
{
	int i;

	if (mv <= gauge_ocv[0])
		return 0;
	for (i = 0; i < 20; i++)
		if (mv < gauge_ocv[i + 1])
			return (GAUGE_FULL / 10000) *
			       (i * 500 + (mv - gauge_ocv[i]) * 500 /
				(gauge_ocv[i + 1] - gauge_ocv[i]));
	return GAUGE_FULL;
}

/*
 * charge_ma: measured current into the battery, 0 when nothing charges it.
 * dt_ms: time since the last call, sleep included.
 */
static inline void gauge_update(struct mt6379_gauge *g, int dt_ms, int vbat_mv,
				int charge_ma, int decic, _Bool full)
{
	int r = gauge_mohm(decic), ma, want;

	if (dt_ms < 0)
		dt_ms = 0;
	if (g->percent < 0) {
		g->load_ma = GAUGE_BOOT_LOAD_MA;
		ma = charge_ma > 0 ? charge_ma : -g->load_ma;
		g->q = gauge_mv_to_q(vbat_mv - ma * r / 1000);
	} else if (dt_ms > GAUGE_SLEEP_MS) {
		/* Slept: the battery rested, so its voltage is a good reference. */
		ma = charge_ma > 0 ? charge_ma : -g->load_ma;
		g->q = (g->q + gauge_mv_to_q(vbat_mv - ma * r / 1000)) / 2;
	} else if (charge_ma > 0) {
		ma = charge_ma;
		g->q += (long long)ma * dt_ms;
		/* Weak pull to the curve, over about 2 h, and only when gentle. */
		if (ma < 2500)
			g->q += (gauge_mv_to_q(vbat_mv - ma * r / 1000) - g->q) /
				7200000 * dt_ms;
	} else {
		ma = (gauge_q_to_mv(g->q) - vbat_mv) * 1000 / r;
		ma = ma < 20 ? 20 : ma > GAUGE_MAX_LOAD_MA ? GAUGE_MAX_LOAD_MA : ma;
		g->load_ma += (ma - g->load_ma) / 8;
		ma = -ma;
		g->q += (long long)ma * dt_ms;
	}
	g->ibat_ma = charge_ma > 0 ? charge_ma : -g->load_ma;
	g->ocv_mv = vbat_mv - g->ibat_ma * r / 1000;

	if (full)
		g->q = GAUGE_FULL;
	if (g->q > GAUGE_FULL)
		g->q = GAUGE_FULL;
	if (g->q < 0)
		g->q = 0;
	want = (int)((g->q + GAUGE_FULL / 200) / (GAUGE_FULL / 100));
	/* 100 only when the charger says so, 0 only when nearly empty for real. */
	if (want > 99 && !full && g->percent != 100)
		want = 99;
	if (want < 1 && vbat_mv > 3400)
		want = 1;
	if (g->percent < 0 || dt_ms > GAUGE_SLEEP_MS) {
		g->percent = want;
		g->step_ms = 0;
		return;
	}
	g->step_ms += dt_ms;
	if (g->step_ms < GAUGE_STEP_MS)
		return;
	/* Never up while discharging nor down while charging. */
	if (want > g->percent && (charge_ma > 0 || full))
		g->percent++;
	else if (want < g->percent && charge_ma <= 0 && !full)
		g->percent--;
	else
		return;
	g->step_ms = 0;
}

/* Take over a count from before a restart if it is close to the estimate. */
static inline int gauge_restore(struct mt6379_gauge *g, unsigned int mah)
{
	long long q = (long long)mah * 3600000, d = q - g->q;

	if (g->percent < 0 || mah > GAUGE_FCC_MAH ||
	    d > GAUGE_RESTORE_MAH * 3600000LL || d < -GAUGE_RESTORE_MAH * 3600000LL)
		return -1;
	g->q = q;
	g->percent = (int)((q + GAUGE_FULL / 200) / (GAUGE_FULL / 100));
	if (g->percent > 99)
		g->percent = 99;
	if (g->percent < 1)
		g->percent = 1;
	g->step_ms = 0;
	return 0;
}
#endif
