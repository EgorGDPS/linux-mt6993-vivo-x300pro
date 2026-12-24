/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PD2502_POLICY_H
#define PD2502_POLICY_H
/* Stock 5 V / 2 A, and 9 V at vivo,9v-ibus-max-ma. Nothing else is requested. */
#define PD2502_SINK_PDO 0x190c8u
#define PD2502_SINK_PDO_9V 0x2d082u
#define PD2502_MAX_MA 2000u
#define PD2502_MAX_MA_9V 1300u

/* Highest input current allowed at a contract voltage, 0 if not allowed. */
static inline unsigned int sink_max_ma(unsigned int mv)
{
	return mv == 5000 ? PD2502_MAX_MA : mv == 9000 ? PD2502_MAX_MA_9V : 0;
}

/* Voltage of a fixed source offer, 0 for any other kind. */
static inline unsigned int source_mv(unsigned int pdo)
{
	return (pdo >> 30) ? 0 : ((pdo >> 10) & 1023) * 50;
}

static inline unsigned int source_ma(unsigned int pdo)
{
	return sink_max_ma(source_mv(pdo)) ? (pdo & 1023) * 10 : 0;
}

/*
 * PPS feeds the 2:1 charge pumps, never the MT6379 buck. The window is twice
 * the usable battery voltage plus drop, the current is a first-tests ceiling.
 */
#define PD2502_PPS_MIN_MV 7000u
#define PD2502_PPS_MAX_MV 10000u
#define PD2502_PPS_MAX_MA 2000u

static inline int is_pps(unsigned int pdo)
{
	return (pdo >> 28) == 0xc;
}

static inline int valid_pps(unsigned int rdo, unsigned int pdo)
{
	unsigned int mv = ((rdo >> 9) & 0xfff) * 20, ma = (rdo & 127) * 50;

	return is_pps(pdo) && !(rdo & (3u << 26)) &&
		mv >= PD2502_PPS_MIN_MV && mv <= PD2502_PPS_MAX_MV &&
		mv >= ((pdo >> 8) & 255) * 100 && mv <= ((pdo >> 17) & 255) * 100 &&
		ma >= 1000 && ma <= PD2502_PPS_MAX_MA && ma <= (pdo & 127) * 50;
}

/* caps: the source's latest offers, unused entries 0. */
static inline int valid_request(unsigned int rdo, const unsigned int *caps)
{
	unsigned int op = ((rdo >> 10) & 1023) * 10;
	unsigned int max = (rdo & 1023) * 10;
	unsigned int pos = rdo >> 28, offered;

	if (pos < 1 || pos > 7 || (rdo & (1u << 27)))
		return 0;
	if (is_pps(caps[pos - 1]))
		return valid_pps(rdo, caps[pos - 1]);
	offered = source_ma(caps[pos - 1]);
	return op >= 100 && op <= offered && op <= max &&
		max <= sink_max_ma(source_mv(caps[pos - 1])) &&
		(max <= offered || (rdo & (1u << 26)));
}

/* The measured input has to be within 5 percent of the contract. */
static inline int valid_vbus(int uv, unsigned int mv)
{
	return uv >= (int)(mv * 950) && uv <= (int)(mv * 1050);
}

static inline int valid_rx(unsigned int count, unsigned int frame, unsigned int hdr)
{
	return frame == 0 && !(hdr & 0x8000) &&
		count == 3 + 4 * ((hdr >> 12) & 7);
}

static inline unsigned int input_ma(unsigned int ma, unsigned int mv)
{
	unsigned int max = sink_max_ma(mv);

	if (!max || ma < 100)
		return 100;
	return (ma > max ? max : ma) / 25 * 25;
}
#endif
