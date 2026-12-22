// SPDX-License-Identifier: GPL-2.0-only
/* PD2502 LK allocates Wi-Fi memory before passing control to Linux. */
#include <linux/libfdt.h>
#include <asm/early_ioremap.h>

#define PD_LOG_BASE 0x47ff70000ULL
#define PD_LOG_SIZE 0x80000
#define PD_DMA_SIZE 0x1900000

struct pd_layout {
	u64 base, scp;
	unsigned int seen;
	unsigned int conflicts;
};

static bool __init pd_record(struct pd_layout *l, const char *line)
{
	static const struct {
		const char *name;
		u32 off, size;
	} expected[] = {
		{ "consys_wifi_emi", 0, 0xc00000 },
		{ "consys_emi", 0xc00000, 0xa00000 },
		{ "shared-dma-pool_wifi-misc-reserve-memory_dma", 0x1600000, 0x100000 },
		{ "shared-dma-pool_wifi-reserve-memory_dma", 0x1700000, PD_DMA_SIZE },
	};
	unsigned long long a, n;
	unsigned int idx, map, i;
	char name[96];
	const char *p = strstr(line, "mblock-R[");

	if (!p)
		return true;
	if (sscanf(p, "mblock-R[%u].start: 0x%llx, size: 0x%llx map:%u name:%95s",
		   &idx, &a, &n, &map, name) != 5 || !n || a + n < a)
		return false;
	if (!strcmp(name, "reserve-memory-scp_share")) {
		if (map || (l->scp && l->scp != a))
			return false;
		l->scp = a;
		return true;
	}
	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		u64 base = a - expected[i].off;

		if (strcmp(name, expected[i].name))
			continue;
		if (map || n != expected[i].size ||
		    (base != 0xe5000000 && base != 0xe9000000 &&
		     base != 0xea000000) ||
		    (l->base && base != l->base))
			return false;
		l->seen |= BIT(i);
		l->base = base;
		return true;
	}
	if (a < 0xec000000 && a + n > 0xe9000000)
		l->conflicts |= BIT(0);
	if (a < 0xed000000 && a + n > 0xea000000)
		l->conflicts |= BIT(1);
	if (a < 0xe8000000 && a + n > 0xe5000000)
		l->conflicts |= BIT(2);
	return true;
}

static u64 __init pd_dma_base(void)
{
	struct pd_layout l = {};
	char line[256];
	unsigned int off, j, used = 0;
	bool ok = true;

	for (off = 0; off < PD_LOG_SIZE; off += SZ_64K) {
		char *log = early_memremap_ro(PD_LOG_BASE + off, SZ_64K);

		if (!log)
			return 0;
		if (!off && memcmp(log, "PL_L", 4))
			ok = false;
		for (j = 0; ok && j < SZ_64K; j++) {
			if (log[j] && log[j] != '\n') {
				if (used < sizeof(line) - 1)
					line[used++] = log[j];
				continue;
			}
			if (used) {
				line[used] = 0;
				ok = pd_record(&l, line);
				used = 0;
			}
		}
		early_memunmap(log, SZ_64K);
		if (!ok)
			return 0;
	}
	if (l.seen != 15 || l.scp < l.base + 0x3000000 ||
	    (l.conflicts & BIT(l.base == 0xe5000000 ? 2 :
				   l.base == 0xea000000)))
		return 0;
	return l.base + 0x1700000;
}

/* Both reg properties must agree before either changes. Keep the original
 * restricted pool when LK omitted or truncated the reservation table. */
static void __init pd_fix_dma(void *dt)
{
	int mem, pool, len, i, match = -1;
	fdt64_t *ram, *region;
	u64 base;

	if (!dt || fdt_check_header(dt) ||
	    fdt_node_check_compatible(dt, 0, "vivo,pd2502"))
		return;
	mem = fdt_path_offset(dt, "/memory@80000000");
	pool = fdt_path_offset(dt, "/reserved-memory/wifi@eb800000");
	if (mem < 0 || pool < 0 ||
	    fdt_node_check_compatible(dt, pool, "restricted-dma-pool"))
		return;
	region = fdt_getprop_w(dt, pool, "reg", &len);
	if (!region || len != 16 || fdt64_ld(region) != 0xeb800000 ||
	    fdt64_ld(region + 1) != SZ_8M)
		return;
	ram = fdt_getprop_w(dt, mem, "reg", &len);
	if (!ram || len <= 0 || len % 16)
		return;
	for (i = 0; i < len / 8; i += 2) {
		u64 start = fdt64_ld(ram + i), end = start + fdt64_ld(ram + i + 1);

		if (end <= start || (start < PD_LOG_BASE + PD_LOG_SIZE && end > PD_LOG_BASE))
			return;
		if (start >= 0xed000000 || end <= 0xe9000000)
			continue;
		if (match >= 0 || start != 0xeb800000 || end != 0xec000000)
			return;
		match = i;
	}
	if (match < 0)
		return;
	base = pd_dma_base();
	if (!base)
		return;
	fdt64_st(region, base);
	fdt64_st(region + 1, PD_DMA_SIZE);
	memcpy(ram + match, region, 16);
	pr_info("PD2502: selected LK Wi-Fi DMA pool at %#llx (25 MiB)\n", base);
}
