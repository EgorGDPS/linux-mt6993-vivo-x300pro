// SPDX-License-Identifier: GPL-2.0-only
/* Host-only PD partner simulation. This file is never linked into the module. */
#ifdef __KERNEL__
#error Host test only
#endif
#include <assert.h>
#include <stdio.h>
#include "policy.h"

enum phase { BASE, REQUEST, ACCEPTED, READY };
struct sim {
	enum phase phase;
	unsigned int rdo, ma;
};

static void reset(struct sim *s)
{
	*s = (struct sim){ .phase = BASE, .ma = 100 };
}

static void offer(struct sim *s, const unsigned int *pdo, unsigned int n)
{
	unsigned int i;

	reset(s);
	if (!n || n > 7 || !source_ma(pdo[0]))
		return;
	for (i = 1; i < n; i++) {
		unsigned int ma = (pdo[i] & 1023) * 10;

		if ((pdo[i] >> 30) || ((pdo[i] >> 10) & 1023) != 180 ||
		    ma < 1300 || ma > 5000)
			continue;
		/* PD2502 vivo,9v-ibus-max-ma = 0x514, fixed RDO in 10 mA units. */
		s->rdo = ((i + 1) << 28) | (130u << 10) | 130u;
		s->phase = REQUEST;
		return;
	}
}

static void control(struct sim *s, unsigned int type, unsigned int measured_mv)
{
	if (type == 3 && s->phase == REQUEST) { /* Accept */
		s->phase = ACCEPTED;
	} else if (type == 6 && s->phase == ACCEPTED &&
		   measured_mv >= 8550 && measured_mv <= 9450) { /* PS_RDY */
		s->phase = READY;
		s->ma = 1300;
	} else {
		reset(s);
	}
}

int main(void)
{
	const unsigned int pdo[] = { 0x1912c, 0x2d12c, 0x4b12c, 0x6412c };
	unsigned int bad[] = { 0x1912c, 0 };
	struct sim s;
	unsigned int i;

	offer(&s, pdo, 4);
	assert(s.phase == REQUEST && s.rdo == 0x20020882 && s.ma == 100);
	/* Shipping test module must still reject this host-only request. */
	assert(!valid_request(s.rdo, source_ma(pdo[0])));
	control(&s, 3, 5000);
	assert(s.phase == ACCEPTED && s.ma == 100);
	control(&s, 6, 9000);
	assert(s.phase == READY && s.ma == 1300);
	printf("Simulated 9 V contract: RDO 0x%08x, %u mA, %u mW\n",
	       s.rdo, s.ma, 9 * s.ma);
	reset(&s);
	assert(!s.rdo && s.ma == 100);
	for (i = 0; i < 1024; i++) {
		bad[1] = (180u << 10) | i;
		offer(&s, bad, 2);
		assert((s.phase == REQUEST) == (i >= 130 && i <= 500));
		bad[1] |= 3u << 30;
		offer(&s, bad, 2);
		assert(s.phase == BASE);
	}
	for (i = 0; i < 1024; i++) {
		bad[1] = (i << 10) | 300;
		offer(&s, bad, 2);
		assert((s.phase == REQUEST) == (i == 180));
	}
	offer(&s, pdo, 1);
	assert(s.phase == BASE);
	offer(&s, pdo, 4);
	control(&s, 6, 9000);
	assert(s.phase == BASE);
	for (i = 0; i <= 21000; i++) {
		offer(&s, pdo, 4);
		control(&s, 3, 5000);
		control(&s, 6, i);
		assert((s.phase == READY) == (i >= 8550 && i <= 9450));
	}
	offer(&s, pdo, 4);
	control(&s, 4, 5000); /* Reject */
	assert(s.phase == BASE && s.ma == 100);
	assert(valid_request(0x100320c8, source_ma(pdo[0])));
	puts("Simulated rejection, detach, unexpected PS_RDY and 5 V fallback checks passed");
}
