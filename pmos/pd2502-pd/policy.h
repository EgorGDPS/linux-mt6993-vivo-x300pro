/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PD2502_POLICY_H
#define PD2502_POLICY_H
/* Stock fixed 5 V sink PDO. Never select another source object. */
#define PD2502_SINK_PDO 0x190c8u
#define PD2502_MAX_MA 2000u

static inline unsigned int source_ma(unsigned int pdo)
{
	if ((pdo >> 30) || ((pdo >> 10) & 1023) != 100)
		return 0;
	return (pdo & 1023) * 10;
}

static inline int valid_request(unsigned int rdo, unsigned int offered)
{
	unsigned int op = ((rdo >> 10) & 1023) * 10;
	unsigned int max = (rdo & 1023) * 10;

	return (rdo >> 28) == 1 && !(rdo & (1u << 27)) &&
		op >= 100 && op <= offered && op <= max &&
		max <= PD2502_MAX_MA &&
		(max <= offered || (rdo & (1u << 26)));
}

static inline int valid_rx(unsigned int count, unsigned int frame, unsigned int hdr)
{
	return frame == 0 && !(hdr & 0x8000) &&
		count == 3 + 4 * ((hdr >> 12) & 7);
}

static inline unsigned int input_ma(unsigned int ma, unsigned int mv)
{
	if (mv != 5000 || ma < 100)
		return 100;
	if (ma > PD2502_MAX_MA)
		return PD2502_MAX_MA;
	return ma / 25 * 25;
}
#endif
