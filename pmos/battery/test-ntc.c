#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "mt6379-ntc.h"
int main(void)
{
	/* vivo's 1-degree table */
	static const struct { int c, r; } v[] = {{-40,4251000},{-35,3005000},{-25,1554000},{-9,589000},{-7,525300},{-3,419500},{0,355600},{2,319100},{3,302400},{7,244700},{8,232200},{12,189000},{13,179700},{17,147200},{18,140100},{22,115400},{23,110000},{25,100000},{27,91040},{28,86900},{32,72320},{33,69120},{37,57810},{38,55310},{42,46490},{43,44530},{44,42670},{45,40900},{46,39210},{48,36060},{53,29360},{58,24040},{63,19780},{68,16360},{75,12640},{85,8889},{95,6357}};
	double worst = 0, hot = 0;
	for (unsigned i = 0; i < sizeof(v) / sizeof(*v); i++) {
		double p = 1 / (1. / v[i].r - 1. / 390000 * 0), r = p * 390000 / (p + 390000);
		(void)r;
		/* The driver undoes the parallel resistor: seen = R || 390k */
		double mv = 1840 * r / (47000 + r); int t = ntc_mv_to_decic((int)(mv + .5));
		double e = fabs(t - v[i].c * 10.);
		if (v[i].c >= 0 && v[i].c <= 60) hot = fmax(hot, e);
		if (v[i].c >= -20) worst = fmax(worst, e);
	}
	printf("worst error 0..60 C: %.1f, from -20 C: %.1f (tenths)\n", hot, worst); assert(hot <= 6);
	/* Android at the same moment: raw 1700 -> 25.7 C; mv 1145 -> 25.7, 1144 -> 25.8 */
	printf("raw 1700 -> %d, 1145 mV -> %d\n", ntc_mv_to_decic(ntc_raw_to_mv(1700)), ntc_mv_to_decic(1145));
	assert(abs(ntc_mv_to_decic(ntc_raw_to_mv(1700)) - 257) <= 2 && abs(ntc_mv_to_decic(1145) - 257) <= 2);
	assert(abs(ntc_raw_to_mv(2727) - 1840) < 40);
	int last = 100000, bad = 0;
	for (int raw = 0; raw < 4096; raw++) { int t = ntc_mv_to_decic(ntc_raw_to_mv(raw)); if (t == -1000) { bad++; continue; } assert(t <= last && t >= -400 && t <= 990); last = t; }
	assert(ntc_mv_to_decic(0) == -1000 && ntc_mv_to_decic(1840) == -1000 && ntc_mv_to_decic(1800) == -1000 && ntc_mv_to_decic(50) == -1000 && ntc_mv_to_decic(-5) == -1000);
	printf("all 4096 raw values monotonic, %d rejected\n", bad);
	return 0;
}
