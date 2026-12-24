#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "mt6379-gauge.h"
/* Simulated cell: true charge, own curve error, own resistance incl. a slow part, ADC noise. */
struct cell { double q, r, r2, v2, bias; };
static double volt(struct cell *c, double ma, double dt)
{
	double a = 1 - exp(-dt / 60); c->q += ma * dt / 3600;
	c->v2 += (ma * c->r2 / 1000 - c->v2) * a;
	if (c->q > GAUGE_FCC_MAH) c->q = GAUGE_FCC_MAH;
	if (c->q < 0) c->q = 0;
	return gauge_q_to_mv((long long)(c->q * 3600000)) + c->bias + ma * c->r / 1000 + c->v2 + (rand() % 5 - 2);
}
static double worst; static int jumps;
static void run(struct mt6379_gauge *g, struct cell *c, double ma, int secs, int settle)
{
	for (int t = 0; t < secs; t++) {
		double load = ma < 0 ? ma * (.4 + (t / 20 % 5) * .3) : ma;
		int before = g->percent; double v = volt(c, load, 1);
		gauge_update(g, 1000, (int)v, ma > 0 ? (int)ma : 0, 320, 0);
		if (before >= 0 && abs(g->percent - before) > 1) jumps++;
		if (before >= 0 && ma < 0) assert(g->percent <= before);
		if (before >= 0 && ma > 0) assert(g->percent >= before);
		assert(g->percent >= 0 && g->percent <= 100);
		if (t > settle) { double e = fabs(g->percent - c->q / GAUGE_FCC_MAH * 100); if (e > worst) worst = e; }
	}
}
int main(void)
{
	for (int i = 0; i <= 10000; i += 7) {
		long long q = GAUGE_FULL / 10000 * i, b = gauge_mv_to_q(gauge_q_to_mv(q));
		assert(llabs(b - q) < GAUGE_FULL / 100 * 1);
	}
	for (int t = -200; t < 600; t++) assert(gauge_mohm(t) >= gauge_mohm(t + 1) && gauge_mohm(t) >= 50);
	double all = 0;
	for (int s = 15; s <= 85; s += 10) for (int b = -10; b <= 10; b += 10) for (int k = 0; k < 3; k++) {
		struct cell c = { s * 65.1, 40 + 10 * k, 10, 0, b }; struct mt6379_gauge g = { .percent = -1 };
		worst = 0; run(&g, &c, -500, 3600, 600); double d = worst;
		worst = 0; run(&g, &c, 3700, 900, 0); double p = worst;      /* PPS */
		worst = 0; run(&g, &c, 2200, 1200, 0); double n = worst;    /* 9 V */
		worst = 0; run(&g, &c, -900, 3600, 0); double e = worst;
		if (k == 1) printf("start %2d%% curve %+3d mV: worst error discharge %.1f, PPS %.1f, 9 V %.1f, discharge %.1f\n", s, b, d, p, n, e);
		all = fmax(all, fmax(fmax(d, p), fmax(n, e)));
	}
	struct mt6379_gauge g = { .percent = -1 };
	gauge_update(&g, 0, 4450, 300, 320, 0); assert(g.percent <= 99);
	for (int i = 0; i < 40; i++) gauge_update(&g, 1000, 4460, 100, 320, 1);
	assert(g.percent == 100);
	gauge_update(&g, 8 * 3600000, 4100, 0, 320, 0); assert(g.percent < 95 && g.percent > 60);
	gauge_update(&g, -5, 0, 0, -400, 0); gauge_update(&g, 1000, 9999, 20000, 900, 0);
	{ struct mt6379_gauge r = { .percent = -1 }; assert(gauge_restore(&r, 3000));
	gauge_update(&r, 0, 3920, 0, 320, 0); long long q = r.q; int near = q / 3600000 + 500;
	assert(gauge_restore(&r, near + 400) && r.q == q); assert(gauge_restore(&r, 6511) && gauge_restore(&r, 4294967295u) && gauge_restore(&r, 0));
	assert(!gauge_restore(&r, near) && abs(r.percent - near * 100 / 6510) <= 1); }
	printf("worst overall %.1f %%, jumps %d\n", all, jumps); assert(!jumps);
	return all > 12;
}
