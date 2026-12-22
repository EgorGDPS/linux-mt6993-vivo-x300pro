// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 MD1 CCIF Stage 2 Handshake (HS1 -> HS2 + Ringbuf Monitor)
 * Zero writes to flash, nvram, nvdata, nvcfg, protect1, or protect2!
 */

#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/string.h>

#define MTK_SIP_KERNEL_CCCI_CONTROL	0xc2000505UL

#define CKSYS_TOP_PHYS			0x1c210000ULL
#define SPM_MD1_PWR_CON_PHYS		0x1c004e00ULL
#define EMI_PROT1_BASE_PHYS		0x1431c000ULL
#define EMI_PROT2_BASE_PHYS		0x11044000ULL
#define EMI_PROT3_BASE_PHYS		0x11084000ULL
#define CCIF_AP_BASE_PHYS		0x142c0000ULL
#define CCIF_MD_BASE_PHYS		0x142c1000ULL
#define INFRACFG_AO_BASE_PHYS		0x10001000ULL
#define CCIF_HW_RST_OFF			0xf30U
#define CCIF_HW_RST_BIT			BIT(20)

/* Dynamic live addresses read from ccci_tag_mem @ 0xbffe0000 */
#define CCCI_TAG_MEM_PHYS		0xbffe0000ULL
#define CCCI_TAG_MEM_SIZE		0x2000UL
static u64 g_nc_smem_base = 0xd0000000ULL;
static u32 g_nc_smem_size = 0x00140000U;
static u64 g_c_smem_base = 0xf2000000ULL;
static u32 g_c_smem_size = 0x04160000U;
static u64 g_md_bank0_base = 0xd0ce0000ULL;
#define NC_SMEM_BASE_PHYS		g_nc_smem_base
#define NC_SMEM_SIZE			g_nc_smem_size
#define SMEM_RT_OFF			0x1e800U	/* user 14, size 0x1000 */
#define SMEM_RT_SIZE			0x1000U
#define SMEM_CCIF_OFF			0x54000U	/* user 19, size 0xb4400 */
#define SMEM_CCIF_SIZE			0xb4400U

static void load_smem_bases_from_tags(void)
{
	void *tags = memremap(CCCI_TAG_MEM_PHYS, CCCI_TAG_MEM_SIZE, MEMREMAP_WB);
	u8 *p;
	u32 off = 0;
	int n = 0;

	if (!tags)
		return;
	p = (u8 *)tags;
	while (off + 76 < CCCI_TAG_MEM_SIZE && n < 32) {
		char name[65];
		u32 dlen, next_off;
		u8 *data = p + off + 76;

		memcpy(name, p + off, 64);
		name[64] = '\0';
		if (!name[0])
			break;
		memcpy(&dlen, p + off + 68, 4);
		memcpy(&next_off, p + off + 72, 4);
		if (next_off <= off || next_off > CCCI_TAG_MEM_SIZE)
			break;
		if (!strcmp(name, "nc_smem_layout") && dlen >= 8)
			memcpy(&g_nc_smem_base, data, 8);
		else if (!strcmp(name, "c_smem_layout") && dlen >= 8)
			memcpy(&g_c_smem_base, data, 8);
		else if (!strcmp(name, "md_bank0_base") && dlen >= 8)
			memcpy(&g_md_bank0_base, data, 8);
		else if (!strcmp(name, "md1_bank4_cache_info") && dlen >= 16)
			memcpy(&g_c_smem_size, data + 12, 4);
		off = next_off;
		n++;
	}
	memunmap(tags);
	pr_info("md1_hs2: tags -> bank0=0x%llx nc_smem=0x%llx(0x%x) c_smem=0x%llx(0x%x)\n",
		g_md_bank0_base, g_nc_smem_base, g_nc_smem_size, g_c_smem_base, g_c_smem_size);
}

#define CCCI_MAGIC			0x43434349U	/* "CCCI" */
#define MD_INIT_CHK_ID			0x5555ffffU
#define RB_HEAD_PATTERN			(0xeeeeeeeeeeeeeeeeULL & 0xfe0001fffe0001ffULL)
#define RB_TAIL_PATTERN			0xff0000ffff0000ffULL

static int rt_ver = 2;
module_param(rt_ver, int, 0444);

static int tx_ch = 15;
module_param(tx_ch, int, 0444);

static int md_view;
module_param(md_view, int, 0444);

static int rt_hdr1_raw;
module_param(rt_hdr1_raw, int, 0444);

static int rt_hdr2 = 1;
module_param(rt_hdr2, int, 0444);

static int rt_sram_off = 0x1f0;
module_param(rt_sram_off, int, 0444);

static int wait_ms = 3000;
module_param(wait_ms, int, 0444);

static int ack_all;
module_param(ack_all, int, 0444);

static int skip_pwr;
module_param(skip_pwr, int, 0444);

static int keep;
module_param(keep, int, 0444);

/* Exact t1_0x80 / r1_0xc0 queue sizes from ccci_ccif.ko (.rodata+0x80/+0xc0) */
static const u32 ccif_tx_sz[16] = {
	0x14000, 0x14000, 0x0a000, 0x14000,
	0x05000, 0x05000, 0x0c000, 0x00000,
	0x02000, 0x04000, 0, 0, 0, 0, 0, 0
};
static const u32 ccif_rx_sz[16] = {
	0x20000, 0x0a000, 0x02000, 0x0a000,
	0x05000, 0x05000, 0x0c000, 0x00000,
	0x02000, 0x04000, 0, 0, 0, 0, 0, 0
};

struct rb_desc {
	u32 off;
	u32 rx_len;
	u32 tx_len;
};

static struct rb_desc g_rb[16];

static void ccci_smc(u64 a1, u64 a2, u64 a3, struct arm_smccc_res *out)
{
	struct arm_smccc_res res = {};

	arm_smccc_smc(MTK_SIP_KERNEL_CCCI_CONTROL, a1, a2, a3, 0, 0, 0, 0, &res);
	if (out)
		*out = res;
}

static void dump_ascii_lines(const char *prefix, void __iomem *base,
			     u32 off, u32 len)
{
	u32 i, j, w[4];
	u8 b[16];
	char ascii[17];

	for (i = 0; i < len; i += 16) {
		w[0] = readl(base + off + i);
		w[1] = readl(base + off + i + 4);
		w[2] = readl(base + off + i + 8);
		w[3] = readl(base + off + i + 12);
		if (!(w[0] | w[1] | w[2] | w[3]))
			continue;
		memcpy(b, w, 16);
		for (j = 0; j < 16; j++)
			ascii[j] = (b[j] >= 0x20 && b[j] < 0x7f) ? b[j] : '.';
		ascii[16] = '\0';
		pr_info("md1_hs2: %s+0x%04x: %08x %08x %08x %08x |%s|\n",
			prefix, off + i, w[0], w[1], w[2], w[3], ascii);
	}
}

/* Exception rings in user 20, rx == tx (ccci_ccif.ko .rodata+0x180) */
#define SMEM_CCIF_EX_OFF	0x108400U
#define SMEM_CCIF_EX_SIZE	0x1e400U
static const u32 ccif_ex_sz[16] = { 0x3000, 0x8000, 0x2000, 0, 0, 0, 0x2000 };

static void init_ccif_ex_ringbufs(void __iomem *nc_smem)
{
	u32 off = SMEM_CCIF_EX_OFF;
	int q;

	memset_io(nc_smem + off, 0, SMEM_CCIF_EX_SIZE);
	for (q = 0; q < 16; q++) {
		u32 sz = ccif_ex_sz[q], tot = 2 * sz + 0x28;
		void __iomem *rb = nc_smem + off;

		if (off + tot > SMEM_CCIF_EX_OFF + SMEM_CCIF_EX_SIZE)
			break;
		writeq(RB_HEAD_PATTERN, rb);
		writel(sz, rb + 0x10);
		writel(sz, rb + 0x1c);
		writeq(RB_TAIL_PATTERN, rb + tot - 8);
		off += tot;
	}
	wmb();
	pr_info("md1_hs2: initialized %d exception ringbufs (used=0x%x/0x%x)\n",
		q, off - SMEM_CCIF_EX_OFF, SMEM_CCIF_EX_SIZE);
}

static void init_ccif_ringbufs(void __iomem *nc_smem)
{
	u32 off = SMEM_CCIF_OFF;
	int q;

	memset_io(nc_smem + SMEM_CCIF_OFF, 0, SMEM_CCIF_SIZE);
	for (q = 0; q < 16; q++) {
		u32 rsz = ccif_rx_sz[q];
		u32 tsz = ccif_tx_sz[q];
		u32 tot = rsz + tsz + 0x28;
		void __iomem *rb = nc_smem + off;

		if (off + tot > SMEM_CCIF_OFF + SMEM_CCIF_SIZE) {
			pr_err("md1_hs2: ringbuf[%d] overflow!\n", q);
			break;
		}
		g_rb[q].off = off;
		g_rb[q].rx_len = rsz;
		g_rb[q].tx_len = tsz;

		writeq(RB_HEAD_PATTERN, rb + 0x00);
		writel(0, rb + 0x08);		/* rx_read */
		writel(0, rb + 0x0c);		/* rx_write */
		writel(tsz, rb + 0x10);		/* rodata+0x80, as ccci_create_ringbuf */
		writel(0, rb + 0x14);		/* tx_read */
		writel(0, rb + 0x18);		/* tx_write */
		writel(rsz, rb + 0x1c);		/* rodata+0xc0 */
		writeq(RB_TAIL_PATTERN, rb + tot - 8);
		off += tot;
	}
	wmb();
	pr_info("md1_hs2: initialized 16 CCIF ringbufs @ 0x%llx (used=0x%x/0x%x)\n",
		NC_SMEM_BASE_PHYS + SMEM_CCIF_OFF, off - SMEM_CCIF_OFF, SMEM_CCIF_SIZE);
}

#include "md1_serve.h"

static void check_ringbufs(void __iomem *nc_smem)
{
	int q;

	pr_info("md1_hs2: RB[0] head=%016llx tail=%016llx\n",
		(unsigned long long)readq(nc_smem + g_rb[0].off),
		(unsigned long long)readq(nc_smem + g_rb[0].off + g_rb[0].rx_len + g_rb[0].tx_len + 0x20));
	for (q = 0; q < 16; q++) {
		void __iomem *rb = nc_smem + g_rb[q].off;
		u32 rr, rw, rl, tr, tw, tl;

		if (!g_rb[q].rx_len && !g_rb[q].tx_len)
			continue;
		rr = readl(rb + 0x08);
		rw = readl(rb + 0x0c);
		rl = readl(rb + 0x10);
		tr = readl(rb + 0x14);
		tw = readl(rb + 0x18);
		tl = readl(rb + 0x1c);
		if (rr || rw || tr || tw) {
			pr_info("md1_hs2: RB[%d] RX r=%u w=%u len=%u | TX r=%u w=%u len=%u\n",
				q, rr, rw, rl, tr, tw, tl);
			if (rw != rr) {
				u32 dump = min_t(u32, rw - rr, 64);

				dump_ascii_lines("RB_RX", rb, 0x20 + rr, dump);
			}
			if (tw != tr) {
				u32 dump = min_t(u32, tw - tr, 64);

				dump_ascii_lines("RB_TX", rb, 0x20 + rl + tr, dump);
			}
		}
	}
}

static int fill_rt_features = 1;
module_param(fill_rt_features, int, 0444);

static int send_ex_ack = 1;
module_param(send_ex_ack, int, 0444);

static uint rt_magic = CCCI_MAGIC;
module_param(rt_magic, uint, 0444);

static int fid1_size = 0x10000;
module_param(fid1_size, int, 0444);

static int add_resv_mem;
module_param(add_resv_mem, int, 0444);

static int do_hw_rst;
module_param(do_hw_rst, int, 0444);

static int no_hs2;
module_param(no_hs2, int, 0444);

static int garbage_hs2;
module_param(garbage_hs2, int, 0444);

static u8 g_hs1_feat[64];

/*
 * Stock hands MD1 addresses in its own view (ccci_smem_region base_md_view_phy,
 * ccci_md_all.ko +0x14364 / +0x3b3b4), not offsets into the smem block.
 */
static int md_addr = 1;
module_param(md_addr, int, 0444);

#define MD_NC(off)	((md_addr ? 0x40000000U : 0U) + (u32)(off))
#define MD_C(off)	((md_addr ? 0x42000000U : 0x2000000U) + (u32)(off))

static void write_rt_feat_hdr(void __iomem *base, u32 *off, u8 id, u8 sup, u32 len)
{
	writeb(id, base + *off + 0);
	writeb(sup, base + *off + 1);
	writeb(0, base + *off + 2);
	writeb(0, base + *off + 3);
	writel(len, base + *off + 4);
	*off += 8;
}

static int ccb = 1;	/* 0: tell MD1 there is no CCB (debug log buffer) */
module_param(ccb, int, 0444);

/*
 * CCB (debug log buffer) channel headers. Stock userspace writes these right
 * after the runtime data (ccci_mdinit -> ccci_ccb_init_users); sizes are
 * ccci_md_all.ko ccb_configs_table_2M.
 */
static const struct { u32 dl_page, ul_page, dl_buf, ul_buf; } ccb_cfg[20] = {
	{ 0x400, 0x400, 0x8000, 0x8000 },	{ 0x5000, 0x80, 0x1e000, 0x80 },
	{ 0x200, 0x400, 0x9000, 0x8000 },	{ 0x200, 0x80, 0x8000, 0x80 },
	{ 0x200, 0x80, 0x8000, 0x80 },		{ 0x200, 0x80, 0x20000, 0x80 },
	[6 ... 16] = { 0x80, 0x80, 0x80, 0x80 },
	[17] = { 0x80, 0x80, 0x280, 0x80 },
	[18] = { 0x200, 0x400, 0x4000, 0x4000 },
	[19] = { 0x10400, 0x10400, 0x82000, 0x82000 },
};

/* ccb_configs_table_1M, selected with ccb=2 */
static const struct { u32 dl_page, ul_page, dl_buf, ul_buf; } ccb_cfg_1m[20] = {
	{ 0x400, 0x400, 0x4000, 0x4000 },	{ 0x5000, 0x80, 0x1e000, 0x80 },
	{ 0x200, 0x400, 0x25000, 0x8000 },	{ 0x200, 0x80, 0x1000, 0x80 },
	[4 ... 16] = { 0x80, 0x80, 0x80, 0x80 },
	[17] = { 0x80, 0x80, 0x80, 0x180 },
	[18] = { 0x200, 0x400, 0x4000, 0x4000 },
	[19] = { 0x10400, 0x10400, 0x41000, 0x41000 },
};

static void init_ccb_ctrl(void __iomem *nc_smem)
{
	void __iomem *h = nc_smem + 0x30000;
	int i;

	for (i = 0; i < ARRAY_SIZE(ccb_cfg); i++, h += 64) {
		typeof(&ccb_cfg[0]) c = ccb == 2 ? (void *)&ccb_cfg_1m[i] : &ccb_cfg[i];

		memset_io(h, 0, 64);
		writel(c->dl_page, h + 20);
		writel(c->dl_buf, h + 24);
		writel(0xeeff0011U, h + 28);
		writel(c->ul_page, h + 52);
		writel(c->ul_buf, h + 56);
		writel(0xeeff0011U, h + 60);
	}
	wmb();
}

static void populate_ap_rt_features(void __iomem *nc_smem)
{
	void __iomem *rt = nc_smem + SMEM_RT_OFF;
	u32 off = 0;
	int i;
	struct timespec64 ts;
	u64 cnt;

	memset_io(rt, 0, SMEM_RT_SIZE);
	if (!fill_rt_features) {
		wmb();
		return;
	}

	for (i = 0; i < 64; i++) {
		u8 f = g_hs1_feat[i];
		u8 ver = f & 0xf0;
		u8 mask = f & 0x0f;

		/* Features with mask==0 or mask==1 in HS1 are NOT enabled */
		if (mask == 0) {
			write_rt_feat_hdr(rt, &off, i, ver | 0x00, 0);
			continue;
		}
		if (mask == 1) {
			write_rt_feat_hdr(rt, &off, i, ver | 0x01, 0);
			continue;
		}

		switch (i) {
		case 0: /* BOOT_INFO (16B): normal boot, adc_ok bit */
			write_rt_feat_hdr(rt, &off, 0, ver | 0x02, 16);
			writel(0, rt + off + 0);
			writel(0, rt + off + 4);
			writel(2, rt + off + 8);
			writel(0, rt + off + 12);
			off += 16;
			break;
		case 1: /* EXCEPTION_SHARE_MEMORY (8B): user 12 */
			write_rt_feat_hdr(rt, &off, 1, ver | 0x02, 8);
			writel(MD_NC(0x10000U), rt + off);
			writel((u32)fid1_size, rt + off + 4);
			off += 8;
			break;
		case 2: /* CCIF_SHARE_MEMORY (8B): user 19 */
			write_rt_feat_hdr(rt, &off, 2, ver | 0x02, 8);
			writel(MD_NC(SMEM_CCIF_OFF), rt + off);
			writel(SMEM_CCIF_SIZE, rt + off + 4);
			off += 8;
			break;
		case 6: case 7: case 9: case 12:
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 16);
			writel(0, rt + off + 0);
			writel(0, rt + off + 4);
			writel(0, rt + off + 8);
			writel(0, rt + off + 12);
			off += 16;
			break;
		case 11: /* BOOT_TIME (32B, ver=1): exact 0x20b74 layout */
			ktime_get_real_ts64(&ts);
			cnt = arch_timer_read_counter();
			write_rt_feat_hdr(rt, &off, 11, 0x12, 32);
			writel((u32)(ts.tv_sec & 0xffffffffULL), rt + off + 0);
			writel((u32)((u64)ts.tv_sec >> 32), rt + off + 4);
			writel(0, rt + off + 8);		/* tz_dst */
			writel(0, rt + off + 12);		/* tz_min */
			writel((u32)(ts.tv_nsec / 1000000L), rt + off + 16);
			writel(0, rt + off + 20);
			writel((u32)(cnt & 0xffffffffULL), rt + off + 24);
			writel((u32)(cnt >> 32), rt + off + 28);
			off += 32;
			break;
		case 14: /* user 16 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x28000U), rt + off);
			writel(0x08000U, rt + off + 4);
			off += 8;
			break;
		case 10: /* RAT setting */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 16);
			writel(3, rt + off + 0);
			writel(0, rt + off + 4);
			writel(0, rt + off + 8);
			writel(0, rt + off + 12);
			off += 16;
			break;
		case 15: /* CCB: user 4 control + users 1..3 data (only 1 exists) */
			if (!ccb) {
				write_rt_feat_hdr(rt, &off, i, ver | 0x01, 0);
				break;
			}
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 16);
			writel(MD_NC(0x30000U), rt + off + 0);
			writel(0x01000U, rt + off + 4);
			writel(MD_C(0x200000), rt + off + 8);
			writel(0x3f00000U, rt + off + 12);
			off += 16;
			break;
		case 22:
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 4);
			writel(1, rt + off);
			off += 4;
			break;
		case 45: /* user 41 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x128000U), rt + off);
			writel(0x10000U, rt + off + 4);
			off += 8;
			break;
		case 57: /* user 0 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x24000U), rt + off);
			writel(0x00200U, rt + off + 4);
			off += 8;
			break;
		case 16: /* user 5: DHL raw buffer; MD1 keeps its CCB index table here */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			/* unused upper half of the 63 MB CCB data region */
			writel(MD_C(0x2100000), rt + off);
			writel(0x2000000U, rt + off + 4);
			off += 8;
			break;
		case 25: /* user 11 */
		case 36: /* user 32 */
		case 55: /* user 46 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(0, rt + off);
			writel(0, rt + off + 4);
			off += 8;
			break;
		case 17: /* user 7 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x34000U), rt + off);
			writel(0x02000U, rt + off + 4);
			off += 8;
			break;
		case 18: /* user 8 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x38000U), rt + off);
			writel(0x0b000U, rt + off + 4);
			off += 8;
			break;
		case 20: /* 0xdf0 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 4);
			writel(0xdf0U, rt + off);
			off += 4;
			break;
		case 26: /* user 9 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x44000U), rt + off);
			writel(0x0d000U, rt + off + 4);
			off += 8;
			break;
		case 27: /* RUNTIME_DATA_V2 */
			write_rt_feat_hdr(rt, &off, 27, ver | 0x02, 0);
			break;
		case 28: /* user 20 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x108400U), rt + off);
			writel(0x01e400U, rt + off + 4);
			off += 8;
			break;
		case 30: /* user 22 (c_smem[0]) */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_C(0), rt + off);
			writel(0x0140000U, rt + off + 4);
			off += 8;
			break;
		case 31: /* user 24 (c_smem[3]) */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_C(0x4100000), rt + off);
			writel(0x0060000U, rt + off + 4);
			off += 8;
			break;
		case 32: /* MTEE_ENABLED */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 4);
			writel(0, rt + off);
			off += 4;
			break;
		case 35: /* user 31 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0), rt + off);
			writel(0x10000U, rt + off + 4);
			off += 8;
			break;
		case 38: /* RESV_MEM_INFO (48B) */
			write_rt_feat_hdr(rt, &off, 38, ver | 0x02, 48);
			writel(0x00000000U, rt + off + 0x00);
			writel(0x09520000U, rt + off + 0x04);
			writel((u32)g_md_bank0_base, rt + off + 0x08);
			writel((u32)(g_md_bank0_base >> 32), rt + off + 0x0c);
			writel(0x40000000U, rt + off + 0x10);
			writel(g_nc_smem_size, rt + off + 0x14);
			writel((u32)g_nc_smem_base, rt + off + 0x18);
			writel((u32)(g_nc_smem_base >> 32), rt + off + 0x1c);
			writel(0x42000000U, rt + off + 0x20);
			writel(g_c_smem_size, rt + off + 0x24);
			writel((u32)g_c_smem_base, rt + off + 0x28);
			writel((u32)(g_c_smem_base >> 32), rt + off + 0x2c);
			off += 48;
			break;
		case 56: /* user 33 */
			write_rt_feat_hdr(rt, &off, i, ver | 0x02, 8);
			writel(MD_NC(0x20000U), rt + off);
			writel(0x00200U, rt + off + 4);
			off += 8;
			break;
		default:
			write_rt_feat_hdr(rt, &off, i, ver | 0x01, 0);
			break;
		}
	}
	wmb();
	pr_info("md1_hs2: populated 64 ap_rt_features @ 0x%llx (%u bytes)\n",
		NC_SMEM_BASE_PHYS + SMEM_RT_OFF, off);
}

static void send_hs2_runtime_data(void __iomem *ccif_ap, void __iomem *nc_smem)
{
	u32 hdr_off = (u32)rt_sram_off;
	u32 pay_off = hdr_off + 0x10;
	u32 pay_len = (rt_ver == 2) ? 0x9cU : 0xdcU;
	u32 pkt_len = pay_len + 0x10U;
	void __iomem *hdr = ccif_ap + hdr_off;
	void __iomem *pay = ccif_ap + pay_off;
	u32 busy, i;

	/* Populate ap_runtime_feature area (user 14: 0x1e800..0x1f7ff) */
	populate_ap_rt_features(nc_smem);
	/* Place canaries AFTER memset_io(0x1e800, 0, 0x1000) so only MD1 can alter them! */
	writel(0xaaaaaaaaU, nc_smem + 0x10000);
	writel(0xbbbbbbbbU, nc_smem + 0x10800);
	writel(0xccccccccU, nc_smem + 0x1f000);
	writel(0xddddddddU, nc_smem + 0x1f7fc);
	wmb();

	/* Zero payload region in CCIF_AP SRAM */
	for (i = 0; i < pay_len; i += 4)
		writel(0, pay + i);

	/* Fill runtime header (exact ccif_hif_fill_rt_header) */
	if (garbage_hs2) {
		writel(0xdeadbeefU, hdr + 0x00);
		writel(0xdeadbeefU, hdr + 0x04);
		writel(0xdeadbeefU, hdr + 0x08);
		writel(0xdeadbeefU, hdr + 0x0c);
		writel(0xdeadbeefU, pay + 0x00);
	} else {
		writel(0, hdr + 0x00);
		writel(rt_hdr1_raw ? pay_len : pkt_len, hdr + 0x04);
		writel((u32)rt_hdr2, hdr + 0x08);
		writel(MD_INIT_CHK_ID, hdr + 0x0c);

		/* Fill runtime_data_v2 payload (EXACT md_cd_send_runtime_data_v2 from ccci_md_all.ko!) */
		writel(rt_magic, pay + 0x00);		/* head_pattern (0x43434349) */
		writeb(0x10, pay + 0x05);		/* feature[1]: ver=1, mask=0 */
		writel((u32)rt_ver, pay + 0x44);	/* share_memory_support (2 = v2) */
		writel(MD_NC(SMEM_RT_OFF), pay + 0x48);	/* ap_runtime_data_addr */
		writel(0x800U, pay + 0x4c);		/* ap_runtime_data_size */
		writel(MD_NC(SMEM_RT_OFF + 0x800U), pay + 0x50); /* md_runtime_data_addr */
		writel(0x800U, pay + 0x54);		/* md_runtime_data_size */
		if (rt_ver == 2) {
			writel((md_view || md_addr) ? 0x40000000U : (u32)g_nc_smem_base, pay + 0x58); /* set_md_mpu_noncached_start_addr */
			writel(g_nc_smem_size, pay + 0x5c);      /* set_md_mpu_noncached_total_size */
			writel((md_view || md_addr) ? 0x42000000U : (u32)g_c_smem_base, pay + 0x60);  /* set_md_mpu_cached_start_addr */
			writel(g_c_smem_size, pay + 0x64);       /* set_md_mpu_cached_total_size */
			writel(rt_magic, pay + 0x98);            /* tail_pattern */
		} else {
			writel((u32)g_nc_smem_base, pay + 0x58); /* set_md_mpu_start_addr */
			writel(g_nc_smem_size, pay + 0x5c);      /* set_md_mpu_total_size */
			writel(rt_magic, pay + 0x60);            /* tail_pattern */
		}
	}
	wmb();

	/* Ring MD1 on CCIF channel tx_ch (exact md_ccif_send) */
	busy = readl(ccif_ap + 0x004);
	pr_info("md1_hs2: sending HS2 (ver=%d, hdr=0x%x, len=0x%x, ch=%d, pre_busy=0x%x)\n",
		rt_ver, hdr_off, pkt_len, tx_ch, busy);
	if (busy & BIT(tx_ch)) {
		pr_err("md1_hs2: CCIF TX ch %d BUSY!\n", tx_ch);
		return;
	}
	writel(BIT(tx_ch), ccif_ap + 0x004);	/* BUSY */
	wmb();
	writel((u32)tx_ch, ccif_ap + 0x00c);	/* TCHNUM */
	wmb();
	pr_info("md1_hs2: HS2 rung! START=0x%08x BUSY=0x%08x\n",
		readl(ccif_ap + 0x008), readl(ccif_ap + 0x004));
}

/* prep=1: clear shared memory and build the rings while MD1 is still held, as stock does */
static int prep;
module_param(prep, int, 0444);

static int clear_and_init_smem(void)
{
	void __iomem *nc, *c;

	load_smem_bases_from_tags();
	nc = ioremap_wc(NC_SMEM_BASE_PHYS, NC_SMEM_SIZE);
	c = ioremap_wc(g_c_smem_base, g_c_smem_size);
	if (nc && c) {
		memset_io(nc, 0, NC_SMEM_SIZE);
		memset_io(c, 0, g_c_smem_size);
		init_ccif_ringbufs(nc);
		init_ccif_ex_ringbufs(nc);
		wmb();
		pr_info("md1_hs2: prep: cleared nc and c smem\n");
	}
	if (nc)
		iounmap(nc);
	if (c)
		iounmap(c);
	return nc && c ? 0 : -ENOMEM;
}

static int __init md1_ccif_hs2_init(void)
{
	if (prep)
		return clear_and_init_smem();

	void __iomem *cksys = ioremap(CKSYS_TOP_PHYS, 0x1000);
	void __iomem *pwr = ioremap(SPM_MD1_PWR_CON_PHYS & ~0xfffULL, 0x1000);
	void __iomem *prot1 = ioremap(EMI_PROT1_BASE_PHYS, 0x1000);
	void __iomem *prot2 = ioremap(EMI_PROT2_BASE_PHYS, 0x1000);
	void __iomem *prot3 = ioremap(EMI_PROT3_BASE_PHYS, 0x1000);
	void __iomem *ccif_ap = ioremap(CCIF_AP_BASE_PHYS, 0x1000);
	void __iomem *ccif_md = ioremap(CCIF_MD_BASE_PHYS, 0x1000);
	void __iomem *infracfg = ioremap(INFRACFG_AO_BASE_PHYS, 0x1000);
	void __iomem *nc_smem;
	void __iomem *md_pwr_con;
	struct arm_smccc_res res = {};
	u32 val, rch, prev_rch = 0xffffffffU;
	int i, ret, got_hs1 = 0;

	load_smem_bases_from_tags();
	nc_smem = ioremap_wc(NC_SMEM_BASE_PHYS, NC_SMEM_SIZE);

	if (!cksys || !pwr || !prot1 || !prot2 || !prot3 ||
	    !ccif_ap || !ccif_md || !infracfg || !nc_smem) {
		ret = -ENOMEM;
		goto out;
	}
	md_pwr_con = pwr + (SPM_MD1_PWR_CON_PHYS & 0xfffULL);

	if (!skip_pwr) {
		ccci_smc(0x06, 0x04, 0, &res);
		pr_info("md1_hs2: pre_pwr: cksys=0x%x pwr_con=0x%x prot=[0x%x,0x%x,0x%x] boot0=0x%lx boot1=0x%lx\n",
			readl(cksys), readl(md_pwr_con),
			readl(prot1 + 0x00c), readl(prot2 + 0x08c), readl(prot3 + 0x08c),
			res.a1, res.a2);
		/* 1. Power on MD1 */
		ccci_smc(0x07, 0, 0, NULL);
		ccci_smc(0x14, 1, 0, NULL);
		ccci_smc(0x11, 0, 0, NULL);
		writel(readl(cksys) & ~0x300U, cksys);
		wmb();
		writel(readl(md_pwr_con) | BIT(2), md_pwr_con);
		wmb();
		ret = readl_poll_timeout(md_pwr_con, val, val & BIT(30), 100, 100000);
		if (ret) {
			pr_err("md1_hs2: MTCMOS timeout\n");
			goto out;
		}
		writel(0x3U, prot1 + 0x008);
		readl_poll_timeout(prot1 + 0x00c, val, !(val & 0x3U), 10, 10000);
		writel(0x6U, prot2 + 0x0b0c);
		readl_poll_timeout(prot2 + 0x08c, val, !(val & 0x6U), 10, 10000);
		writel(0x6U, prot3 + 0x0b0c);
		readl_poll_timeout(prot3 + 0x08c, val, !(val & 0x6U), 10, 10000);
		ccci_smc(0x06, 0x09, 0, NULL);
		ccci_smc(0x06, 0x09, 1, NULL);
		ccci_smc(0x06, 0x08, 0x1b51, NULL);
		msleep(25); /* mdsrc-settle-time (0x14 = 20ms) */
		for (i = 0; i < 30; i++) {
			ccci_smc(0x06, 0x04, 0, &res);
			if (res.a1 == 0)
				break;
			msleep(10);
		}
		pr_info("md1_hs2: post_mtcmos(%dms): boot0=0x%lx boot1=0x%lx RCH=0x%x MD_RCH=0x%x\n",
			25 + i * 10, res.a1, res.a2, readl(ccif_ap + 0x010), readl(ccif_md + 0x010));

		/* 2. Reset CCIF stale state + SRAM */
		if (do_hw_rst) {
			writel(CCIF_HW_RST_BIT, infracfg + CCIF_HW_RST_OFF);
			wmb();
			writel(CCIF_HW_RST_BIT, infracfg + CCIF_HW_RST_OFF + 4);
			wmb();
			pr_info("md1_hs2: pulsed CCIF HW reset (infracfg+0xf30 bit 20)\n");
		}
		writel(0x00ffffffU, ccif_ap + 0x014);
		for (i = 0x100; i < 0x340; i += 4)
			writel(0, ccif_ap + i);
		wmb();

		/* 3. Zero ALL NC SMEM first so any post-boot nonzero byte is MD1-written! */
		memset_io(nc_smem, 0, NC_SMEM_SIZE);
		wmb();
		/* Also zero first 64KB of c_smem so we can detect any MD1 write there */
		{
			void __iomem *cs0 = ioremap_wc(g_c_smem_base, 0x10000);

			if (cs0) {
				memset_io(cs0, 0, 0x10000);
				wmb();
				iounmap(cs0);
			}
		}
		/* Verify write to nc_smem[0x10000] sticks via plain ioremap too */
		{
			void __iomem *uc = ioremap(NC_SMEM_BASE_PHYS + 0x10000, 0x1000);

			if (uc) {
				writel(0x11223344U, uc);
				wmb();
				pr_info("md1_hs2: nc_smem+0x10000 rw check: 0x%08x\n", readl(uc));
				writel(0, uc);
				wmb();
				iounmap(uc);
			}
		}
		init_ccif_ringbufs(nc_smem);
		init_ccif_ex_ringbufs(nc_smem);

		/* 4. Release MD1 */
		ccci_smc(0x06, 0x00, 0, NULL);
	} else {
		/* MD1 is already booted & waiting at HS1 — clear stale non-HS1 RCH & init ringbufs */
		u32 sr = readl(ccif_ap + 0x010);

		if (sr & ~BIT(15)) {
			writel(sr & ~BIT(15), ccif_ap + 0x014);
			wmb();
		}
		/* prep=1 already did this before release; do not wipe what MD1 wrote */
		if (0) {
		memset_io(nc_smem, 0, NC_SMEM_SIZE);
		{
			/* stock clears cached smem too (CCB lives there) */
			void __iomem *cs = ioremap_wc(g_c_smem_base, g_c_smem_size);

			if (cs) {
				memset_io(cs, 0, g_c_smem_size);
				iounmap(cs);
				pr_info("md1_hs2: zeroed c_smem 0x%x bytes\n", (u32)g_c_smem_size);
			}
		}
		wmb();
		}
		init_ccif_ringbufs(nc_smem);
		init_ccif_ex_ringbufs(nc_smem);
		wmb();
	}

	/* 5. Wait for HS1 (BIT 15) */
	for (i = 0; i < 100; i++) {
		rch = readl(ccif_ap + 0x010);
		if (rch & BIT(15)) {
			ccci_smc(0x06, 0x04, 0, &res);
			pr_info("md1_hs2: GOT HS1 @ t=%dms RCH=0x%x boot0=0x%lx boot1=0x%lx\n",
				i * 10, rch, res.a1, res.a2);
			dump_ascii_lines("HS1", ccif_ap, 0x100, 0x60);
			for (i = 0; i < 64; i++)
				g_hs1_feat[i] = readb(ccif_ap + 0x114 + i);
			/* ACK HS1 BIT(15) */
			writel(BIT(15), ccif_ap + 0x014);
			wmb();
			got_hs1 = 1;
			break;
		}
		msleep(10);
	}

	if (!got_hs1) {
		ccci_smc(0x06, 0x04, 0, &res);
		pr_err("md1_hs2: TIMEOUT waiting for HS1! RCH=0x%x MD_RCH=0x%x boot0=0x%lx boot1=0x%lx AP+2cc=0x%x\n",
			readl(ccif_ap + 0x010), readl(ccif_md + 0x010),
			res.a1, res.a2, readl(ccif_ap + 0x2cc));
		goto power_off;
	}

	/* 6. Send HS2 runtime data */
	if (!no_hs2) {
		send_hs2_runtime_data(ccif_ap, nc_smem);
		if (ccb)
			init_ccb_ctrl(nc_smem);
	} else
		pr_info("md1_hs2: no_hs2=1 — skipping HS2 TX, watching MD1\n");

	if (serve)
		return serve_start(ccif_ap, nc_smem);

	/* 7. Monitor MD1 reaction */
	{
		int ex_acked = 0, ex_clq_acked = 0;

		for (i = 0; i < wait_ms / 10; i++) {
			rch = readl(ccif_ap + 0x010);
			if (rch != prev_rch) {
				ccci_smc(0x06, 0x04, 0, &res);
				pr_info("md1_hs2: t=%4dms RCH=0x%08x AP_BUSY=0x%x MD_RCH=0x%x boot0=0x%lx boot1=0x%lx\n",
					i * 10, rch, readl(ccif_ap + 0x004),
					readl(ccif_md + 0x010), res.a1, res.a2);
				prev_rch = rch;
				if ((rch & BIT(16)) && send_ex_ack && !ex_acked) {
					writel(BIT(16), ccif_ap + 0x014);
					wmb();
					writel(BIT(16), ccif_ap + 0x004);
					wmb();
					writel(16U, ccif_ap + 0x00c);
					wmb();
					pr_info("md1_hs2: sent ch=16 (EX_ACK), RCH=0x%x\n",
						readl(ccif_ap + 0x010));
					ex_acked = 1;
				} else if ((rch & (BIT(17) | BIT(18))) && ex_acked && send_ex_ack && !ex_clq_acked) {
					writel(rch & 0x00ffffffU, ccif_ap + 0x014);
					wmb();
					writel(BIT(17), ccif_ap + 0x004);
					wmb();
					writel(17U, ccif_ap + 0x00c);
					wmb();
					pr_info("md1_hs2: sent ch=17 (EX_CLEARQ_ACK), RCH=0x%x\n",
						readl(ccif_ap + 0x010));
					ex_clq_acked = 1;
				} else if (ack_all && rch) {
					writel(rch & 0x00ffffffU, ccif_ap + 0x014);
					wmb();
				}
			}
			msleep(10);
		}
	}

	pr_info("md1_hs2: === FINAL CCIF_AP SRAM ===\n");
	dump_ascii_lines("AP", ccif_ap, 0x000, 0x1000);
	pr_info("md1_hs2: === FINAL CCIF_MD ===\n");
	dump_ascii_lines("MD", ccif_md, 0x000, 0x350);
	pr_info("md1_hs2: === RINGBUF CHECK ===\n");
	check_ringbufs(nc_smem);
	pr_info("md1_hs2: === RT FEATURE SMEM CHECK (0x1e800) ===\n");
	dump_ascii_lines("RT", nc_smem, SMEM_RT_OFF, SMEM_RT_SIZE);
	pr_info("md1_hs2: === MD1-WRITTEN NC_SMEM REGIONS (skip 0x1e800..0x1f000) ===\n");
	{
		void *wb = memremap(NC_SMEM_BASE_PHYS, NC_SMEM_SIZE, MEMREMAP_WB);
		void __iomem *uc = ioremap(NC_SMEM_BASE_PHYS, NC_SMEM_SIZE);

		if (uc) {
			u32 off, shown = 0;

			pr_info("md1_hs2: uc+0x10000: %08x %08x %08x %08x (off+0x34=%08x)\n",
				readl(uc + 0x10000), readl(uc + 0x10004),
				readl(uc + 0x10008), readl(uc + 0x1000c),
				readl(uc + 0x10034));
			pr_info("md1_hs2: uc+0x10800: %08x %08x %08x %08x\n",
				readl(uc + 0x10800), readl(uc + 0x10804),
				readl(uc + 0x10808), readl(uc + 0x1080c));
			pr_info("md1_hs2: uc+0x1f000: %08x %08x %08x %08x\n",
				readl(uc + 0x1f000), readl(uc + 0x1f004),
				readl(uc + 0x1f008), readl(uc + 0x1f00c));
			for (off = 0; off < NC_SMEM_SIZE && shown < 300; off += 16) {
				u32 w0, w1, w2, w3;
				u8 b[16];
				char ascii[17];
				int j;

				if (off >= SMEM_RT_OFF && off < SMEM_RT_OFF + 0x800) {
					off = SMEM_RT_OFF + 0x800 - 16;
					continue;
				}
				if (off >= SMEM_CCIF_OFF && off < SMEM_CCIF_OFF + SMEM_CCIF_SIZE) {
					off = SMEM_CCIF_OFF + SMEM_CCIF_SIZE - 16;
					continue;
				}
				w0 = readl(uc + off);
				w1 = readl(uc + off + 4);
				w2 = readl(uc + off + 8);
				w3 = readl(uc + off + 12);
				if (!(w0 | w1 | w2 | w3))
					continue;
				memcpy(b, &w0, 4); memcpy(b + 4, &w1, 4);
				memcpy(b + 8, &w2, 4); memcpy(b + 12, &w3, 4);
				for (j = 0; j < 16; j++)
					ascii[j] = (b[j] >= 0x20 && b[j] < 0x7f) ? b[j] : '.';
				ascii[16] = '\0';
				pr_info("md1_hs2: WR_UC@0x%06x: %08x %08x %08x %08x |%s|\n",
					off, w0, w1, w2, w3, ascii);
				shown++;
			}
			iounmap(uc);
		}
		if (wb) {
			u32 *wp = (u32 *)(wb + 0x10000);

			pr_info("md1_hs2: wb+0x10000: %08x %08x %08x %08x\n",
				wp[0], wp[1], wp[2], wp[3]);
			memunmap(wb);
		}
	}
	if (0) {
		u32 off, shown = 0;

		for (off = 0; off < NC_SMEM_SIZE && shown < 100; off += 16) {
			u32 w0, w1, w2, w3;
			u8 b[16];
			char ascii[17];
			int j;

			if (off >= SMEM_RT_OFF && off < SMEM_RT_OFF + 0x800) {
				off = SMEM_RT_OFF + 0x800 - 16;
				continue;
			}
			if (off >= SMEM_CCIF_OFF && off < SMEM_CCIF_OFF + SMEM_CCIF_SIZE) {
				off = SMEM_CCIF_OFF + SMEM_CCIF_SIZE - 16;
				continue;
			}
			w0 = readl(nc_smem + off);
			w1 = readl(nc_smem + off + 4);
			w2 = readl(nc_smem + off + 8);
			w3 = readl(nc_smem + off + 12);
			if (!(w0 | w1 | w2 | w3))
				continue;
			memcpy(b, &w0, 4);
			memcpy(b + 4, &w1, 4);
			memcpy(b + 8, &w2, 4);
			memcpy(b + 12, &w3, 4);
			for (j = 0; j < 16; j++)
				ascii[j] = (b[j] >= 0x20 && b[j] < 0x7f) ? b[j] : '.';
			ascii[16] = '\0';
			pr_info("md1_hs2: WR@0x%06x: %08x %08x %08x %08x |%s|\n",
				off, w0, w1, w2, w3, ascii);
			shown++;
		}
	}

	/* 2b. Quick peek at 0x1443f000 (CCIF 3rd reg) and 0xf2000000 (c_smem) */
	{
		void __iomem *r3 = ioremap(0x1443f000ULL, 0x1000);
		void __iomem *cs = ioremap_wc(0xf2000000ULL, 0x1000);

		if (r3) {
			pr_info("md1_hs2: 0x1443f000: %08x %08x %08x %08x\n",
				readl(r3), readl(r3 + 4), readl(r3 + 8), readl(r3 + 12));
			dump_ascii_lines("R3", r3, 0, 0x100);
			iounmap(r3);
		}
		if (cs) {
			u32 off, shown = 0;

			pr_info("md1_hs2: c_smem 0x%llx: %08x %08x %08x %08x\n",
				g_c_smem_base,
				readl(cs), readl(cs + 4), readl(cs + 8), readl(cs + 12));
			iounmap(cs);
			cs = ioremap_wc(g_c_smem_base, 0x10000);
			if (cs) {
				for (off = 0; off < 0x10000 && shown < 16; off += 16) {
					u32 w0 = readl(cs + off), w1 = readl(cs + off + 4);
					u32 w2 = readl(cs + off + 8), w3 = readl(cs + off + 12);

					if (w0 | w1 | w2 | w3) {
						pr_info("md1_hs2: CS_WR@0x%04x: %08x %08x %08x %08x\n",
							off, w0, w1, w2, w3);
						shown++;
					}
				}
				pr_info("md1_hs2: c_smem[0..0x10000] nonzero lines: %u\n", shown);
				iounmap(cs);
			}
		}
	}

power_off:
	if (!keep) {
		ccci_smc(0x07, 1, 0, NULL);
		ccci_smc(0x10, 0, 0, NULL);
		writel(readl(md_pwr_con) & ~BIT(2), md_pwr_con);
		writel(readl(cksys) | 0x300U, cksys);
		msleep(2);
		ccci_smc(0x13, 0, 0, NULL);
		ccci_smc(0x13, 1, 0, NULL);
		ccci_smc(0x14, 0, 0, NULL);
		pr_info("md1_hs2: MD1 powered off cleanly\n");
	}
	ret = 0;

out:
	if (nc_smem) iounmap(nc_smem);
	if (infracfg) iounmap(infracfg);
	if (ccif_md) iounmap(ccif_md);
	if (ccif_ap) iounmap(ccif_ap);
	if (prot3) iounmap(prot3);
	if (prot2) iounmap(prot2);
	if (prot1) iounmap(prot1);
	if (pwr) iounmap(pwr);
	if (cksys) iounmap(cksys);
	return ret;
}

static void __exit md1_ccif_hs2_exit(void)
{
	void __iomem *cksys, *pwr;

	if (!s_up)
		return;
	misc_deregister(&s_misc);
	cksys = ioremap(0x1c210000ULL, 0x1000);
	pwr = ioremap(SPM_MD1_PWR_CON_PHYS & ~0xfffULL, 0x1000);
	if (cksys && pwr) {
		void __iomem *c = pwr + (SPM_MD1_PWR_CON_PHYS & 0xfffULL);

		ccci_smc(0x07, 1, 0, NULL);
		ccci_smc(0x10, 0, 0, NULL);
		writel(readl(c) & ~BIT(2), c);
		writel(readl(cksys) | 0x300U, cksys);
		msleep(2);
		ccci_smc(0x13, 0, 0, NULL);
		ccci_smc(0x13, 1, 0, NULL);
		ccci_smc(0x14, 0, 0, NULL);
		pr_info("md1_hs2: MD1 powered off\n");
	}
	if (cksys)
		iounmap(cksys);
	if (pwr)
		iounmap(pwr);
}

module_init(md1_ccif_hs2_init);
module_exit(md1_ccif_hs2_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6993 MD1 CCIF Stage 2 HS1->HS2 Handshake Probe");
