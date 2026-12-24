/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * PD2502 battery thermistor on the MT6379 BATON pin: 100 kOhm at 25 C, pulled
 * up with 47 kOhm to the 1.84 V reference, with 390 kOhm in parallel.
 */
#ifndef MT6379_NTC_H
#define MT6379_NTC_H

#define NTC_VREF_MV	1840
#define NTC_PULL_OHM	47000LL
#define NTC_PAR_OHM	390000LL

static const struct { short c; int ohm; } ntc_table[] = {
	{ -40, 4251000 }, { -30, 2149000 }, { -20, 1135000 }, { -15, 837800 },
	{ -10, 624100 }, { -5, 469100 }, { 0, 355600 }, { 5, 271800 },
	{ 10, 209400 }, { 15, 162500 }, { 20, 127000 }, { 25, 100000 },
	{ 30, 79230 }, { 35, 63180 }, { 40, 50680 }, { 45, 40900 },
	{ 50, 33190 }, { 55, 27090 }, { 60, 22220 }, { 65, 18320 },
	{ 70, 15180 }, { 80, 10580 }, { 90, 7500 }, { 99, 5586 },
};
#define NTC_POINTS	((int)(sizeof(ntc_table) / sizeof(ntc_table[0])))

/* 12-bit reading to millivolts. */
static inline int ntc_raw_to_mv(int raw)
{
	return raw * 2760 / 4096;
}

/* Tenths of a degree, or -1000 when the voltage makes no sense. */
static inline int ntc_mv_to_decic(int mv)
{
	int i, r;

	if (mv <= 0 || mv >= NTC_VREF_MV)
		return -1000;
	r = NTC_PULL_OHM * mv / (NTC_VREF_MV - mv);
	if (r >= NTC_PAR_OHM)
		return -1000;
	r = NTC_PAR_OHM * r / (int)(NTC_PAR_OHM - r);
	if (r > ntc_table[0].ohm || r < ntc_table[NTC_POINTS - 1].ohm)
		return -1000;
	for (i = 1; r < ntc_table[i].ohm; i++)
		;
	return ntc_table[i].c * 10 -
	       (int)((long long)(r - ntc_table[i].ohm) * 10 *
		     (ntc_table[i].c - ntc_table[i - 1].c) /
		     (ntc_table[i - 1].ohm - ntc_table[i].ohm));
}
#endif
