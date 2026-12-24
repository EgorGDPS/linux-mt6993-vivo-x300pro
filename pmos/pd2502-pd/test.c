// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include "policy.h"

int main(void)
{
	/* The 100 W adapter seen on 2026-12-15. */
	const unsigned int caps[7] = { 0x1912c, 0x2d12c, 0x3c12c, 0x4b12c, 0x641f4, 0xc9903264 };
	const unsigned int weak[7] = { 0x19096, 0x2d064 }, none[7] = { 0 };
	unsigned int i, j;

	assert(source_ma(PD2502_SINK_PDO) == 2000 && source_ma(PD2502_SINK_PDO_9V) == 1300);
	assert(source_ma(0x1912c) == 3000 && source_ma(0x2d12c) == 3000);
	assert(source_ma(400u << 10 | 300) == 0);
	assert(source_ma(0xc0000000 | PD2502_SINK_PDO) == 0);
	assert(valid_request(0x100320c8, caps) && valid_request(0x20020882, caps));
	assert(!valid_request(0x100320c8, weak) && !valid_request(0x20020882, weak));
	assert(!valid_request(0x100320c8, none) && !valid_request(0x20020882, none));
	assert(!valid_request(0x20020882 | (1u << 27), caps));
	assert(!valid_request(0x20000000 | (200u << 10) | 200, caps)); /* 9 V / 2 A */
	assert(!valid_request(0x10000000 | (300u << 10) | 300, caps)); /* 5 V / 3 A */
	assert(valid_request(0x14000000 | (100u << 10) | 200, weak));
	/* Every position and current: only 5 V up to 2 A and 9 V up to 1.3 A pass. */
	for (i = 0; i < 16; i++)
		for (j = 0; j < 1024; j++)
			assert(valid_request((i << 28) | (j << 10) | j, caps) ==
			       (j >= 10 && ((i == 1 && j <= 200) || (i == 2 && j <= 130))));
	/* Every PPS voltage and current on the 5-20 V / 5 A offer, position 6. */
	for (i = 0; i < 4096; i++)
		for (j = 0; j < 128; j++)
			assert(valid_request((6u << 28) | (i << 9) | j, caps) ==
			       (i >= 350 && i <= 500 && j >= 20 && j <= 40));
	assert(!valid_request((6u << 28) | (1u << 26) | (415 << 9) | 30, caps));
	assert(!valid_request((6u << 28) | (1u << 27) | (415 << 9) | 30, caps));
	/* A 3.3-5.9 V or a 1 A offer can not be used, nor a fixed position. */
	assert(!valid_pps((6u << 28) | (415 << 9) | 30, 0xc0762164 | 0));
	assert(!valid_pps((6u << 28) | (415 << 9) | 30, 0xc9903214));
	assert(!valid_request((5u << 28) | (415 << 9) | 30, caps));
	for (i = 0; i < 65536; i++) {
		assert(input_ma(i, 5000) <= 2000 && input_ma(i, 9000) <= 1300);
		assert(input_ma(i, 5000) % 25 == 0 && input_ma(i, 9000) % 25 == 0);
		if (i >= 100)
			assert(input_ma(i, 5000) <= i && input_ma(i, 9000) <= i);
		if (i != 5000 && i != 9000)
			assert(input_ma(3000, i) == 100);
	}
	assert(valid_vbus(4750000, 5000) && !valid_vbus(4749999, 5000) && !valid_vbus(5250001, 5000));
	assert(valid_vbus(8550000, 9000) && !valid_vbus(5000000, 9000) && !valid_vbus(9450001, 9000));
	assert(!valid_vbus(9000000, 5000));
	for (i = 0; i < 256; i++) {
		for (j = 0; j < 8; j++) {
			assert(valid_rx(i, 0, j << 12) == (i == 3 + j * 4));
			assert(!valid_rx(i, 1, j << 12));
			assert(!valid_rx(i, 0, 0x8000 | (j << 12)));
		}
	}
	puts("PD request, input current and frame boundary checks passed");
}
