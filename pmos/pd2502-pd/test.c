// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include "policy.h"

int main(void)
{
	unsigned int i, j;
	unsigned int request = (1u << 28) | (200u << 10) | 200;

	assert(source_ma(PD2502_SINK_PDO) == 2000);
	assert(source_ma(0x1912c) == 3000);
	assert(source_ma(180u << 10 | 300) == 0);
	assert(source_ma(400u << 10 | 300) == 0);
	assert(source_ma(0xc0000000 | PD2502_SINK_PDO) == 0);
	assert(valid_request(request, 3000));
	assert(!valid_request(request, 1500));
	assert(!valid_request(request, 0));
	assert(!valid_request(request | (1u << 27), 3000));
	assert(!valid_request(0x20000000 | (100u << 10) | 100, 3000));
	assert(!valid_request(0x10000000 | (300u << 10) | 300, 3000));
	assert(valid_request(0x14000000 | (100u << 10) | 200, 1000));
	for (i = 0; i < 65536; i++) {
		assert(input_ma(i, 5000) <= 2000);
		assert(input_ma(i, 5000) % 25 == 0);
		if (i >= 100)
			assert(input_ma(i, 5000) <= i);
		if (i != 5000)
			assert(input_ma(3000, i) == 100);
	}
	for (i = 0; i < 256; i++) {
		for (j = 0; j < 8; j++) {
			assert(valid_rx(i, 0, j << 12) == (i == 3 + j * 4));
			assert(!valid_rx(i, 1, j << 12));
			assert(!valid_rx(i, 0, 0x8000 | (j << 12)));
		}
	}
	puts("PD request, input current and frame boundary checks passed");
}
