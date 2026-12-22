// SPDX-License-Identifier: GPL-2.0
/*
 * MT6993 modem data path (DPMAIF v3) for the Linux WWAN subsystem.
 *
 * Hardware sequences follow MediaTek's GPL eccci driver
 * (ccci_dpmaif_com.c, ccci_dpmaif_drv_v3.c, ccci_dpmaif_bat.c).
 *
 * Exposes a WWAN device: raw-IP network links (link id = MD channel id,
 * "wwan0" is link 0) and an AT port fed by the CCIF transport module.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/interrupt.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/irqdomain.h>
#include <linux/dma-mapping.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/if_arp.h>
#include <linux/ip.h>
#include <linux/ipv6.h>
#include <linux/iopoll.h>
#include <linux/delay.h>
#include <linux/wwan.h>

#include "mt6993_dpmaif_regs.h"
#include "mt6993_wwan.h"

#define AO_UL_PHYS		0x14117000
#define PD_UL_PHYS		0x1410d000
#define PD_MD_MISC_PHYS		0x1410c000
#define PD_SRAM_PHYS		0x1410e000
#define AO_DL_SRAM1_PHYS	0x14100000
#define PD_DL_CFG2_PHYS		0x14101000
#define INFRA_AO_PHYS		0x10001000
#define IFR_AO_MEM_PHYS		0x14126000	/* clock gates, reset, glitch */
#define IFR_PD_PHYS		0x14136000	/* reset */

#define DPMAIF_SPI0		0x34e
#define DPMAIF_SPI1		0x34f

#define RXQ_NUM			2
#define TXQ_NUM			4
#define BAT_CNT			16384
#define PIT_CNT			(BAT_CNT * 2)
#define DRB_CNT			2048
#define PKT_BUF_SZ		(128 * 13)
#define FRG_BUF_SZ		(128 * 15)
#define HW_MTU_SZ		(3 * 1024 + 8)
#define NUM_LINKS		8
#define DRB_DTYP_PD		0
#define DRB_DTYP_MSG		1
#define BAT_REMAIN_MIN_SZ	64

/* descriptors, layouts as in ccci_dpmaif_com.h */
struct pit_normal {
	u32 packet_type:1, c_bit:1, buffer_type:1, buffer_id:13, data_len:16;
	u32 p_data_addr;
	u32 data_addr_ext;
	u32 pit_seq:8, h_bid:3, rsv2:5, ig:1, bi_f:2, header_offset:5,
	    ulq_done:6, dlq_done:2;
};

struct pit_msg {
	u32 packet_type:1, c_bit:1, check_sum:2, error_bit:1, src_qid:3,
	    hpc_idx:4, rsv:4, channel_id:8, network_type:3, rsv2:4, dp:1;
	u32 rsv3, rsv4, rsv5;
};

struct bat_entry {
	u32 p_buffer_addr;
	u32 addr_ext;
};

struct drb_pd {
	u32 dtyp:2, c_bit:1, rsv:5, addr_ext:8, data_len:16;
	u32 p_data_addr;
};

struct drb_msg {
	u32 dtyp:2, c_bit:1, rsv:13, packet_len:16;
	u32 count_l:16, channel_id:8, network_type:3, r:1, ipv4:1, l4:1, rsv2:2;
};

struct rx_buf {
	struct sk_buff *skb;
	dma_addr_t dma;
};

struct frg_buf {
	void *va;
	dma_addr_t dma;
};

struct tx_buf {
	struct sk_buff *skb;
	dma_addr_t dma;
	u16 len;
};

struct rxq {
	struct napi_struct napi;
	struct dpmaif *d;
	int idx;
	int irq;
	struct pit_normal *pit;
	dma_addr_t pit_dma;
	u32 pit_rd;
	u8 seq;
	/* packet being assembled */
	struct sk_buff *head;
	u8 chan, csum, dp;
	unsigned long pkts, seq_err, drops;
};

struct txq {
	struct drb_pd *drb;
	dma_addr_t drb_dma;
	struct tx_buf *buf;
	u32 wr, rel;
};

struct dpmaif {
	struct device *dev;
	void __iomem *ao_ul, *pd_ul, *md_misc, *sram, *ao_dl_sram1, *dl_cfg2;
	void __iomem *infra_ao, *ifr_ao_mem, *ifr_pd;
	/* derived bases */
	void __iomem *ao_dl, *pd_dl, *misc, *dl_lro, *ao_dl_sram, *ao_ul_sram;

	struct net_device *napi_dev;
	struct rxq rxq[RXQ_NUM];
	struct txq txq[TXQ_NUM];
	struct napi_struct tx_napi;
	spinlock_t tx_lock;
	bool irqs_on;

	spinlock_t bat_lock;
	struct bat_entry *bat, *fbat;
	dma_addr_t bat_dma, fbat_dma;
	struct rx_buf *rxb;
	struct frg_buf *frgb;
	u32 bat_wr, fbat_wr;

	struct net_device __rcu *links[NUM_LINKS];
};

struct link_priv {
	struct dpmaif *d;
	u8 chan;
};

static struct dpmaif *g_d;

static bool lro;
module_param(lro, bool, 0444);
MODULE_PARM_DESC(lro, "hardware receive aggregation (default off)");

#define RD(base, off)		readl((d)->base + (off))
#define WR(base, off, v)	writel((v), (d)->base + (off))

static int poll_clear(void __iomem *reg, u32 mask, const char *what)
{
	u32 v;
	int ret = readl_poll_timeout_atomic(reg, v, !(v & mask), 1, 100000);

	if (ret)
		pr_err("mt6993_dpmaif: timeout: %s (%#x)\n", what, v);
	return ret;
}

#define POLL_CLR(base, off, mask) poll_clear(d->base + (off), (mask), #off)

static void rmw(void __iomem *reg, u32 clr, u32 set)
{
	writel((readl(reg) & ~clr) | set, reg);
}

#define RMW(base, off, clr, set) rmw(d->base + (off), (clr), (set))

/* ---------------------------------------------------------------- init */

static int hw_common_init(struct dpmaif *d)
{
	static const u32 sram_init[][2] = {
		{0xFFFF0100, 0x8033F000}, {0xFFFF0200, 0x801DF000},
		{0xFFFF0400, 0x805FF000}, {0xFFFF1000, 0x8033F000},
		{0xFFFF4000, 0x80443000}, {0xFFFF8000, 0x80177000},
	};
	int i;

	writel(BIT(30), d->ifr_ao_mem + 0xC24);		/* glitch protect off */
	writel(BIT(2) | BIT(3), d->ifr_ao_mem + 0xD28);	/* ungate clocks */
	udelay(10);
	dev_info(d->dev, "prot=%#x cg=%#x\n", readl(d->ifr_ao_mem + 0xC20),
		 readl(d->ifr_ao_mem + 0xD20));

	RMW(md_misc, DPMAIF_AO_DL_MODE_SEL, BIT(0), BIT(2));	/* P2 mode */

	for (i = 0; i < ARRAY_SIZE(sram_init); i++) {
		WR(misc, NRL2_DPMAIF_AP_MISC_SRAM_INIT_SET1, sram_init[i][0]);
		WR(misc, NRL2_DPMAIF_AP_MISC_SRAM_INIT_SET0, sram_init[i][1]);
		if (POLL_CLR(misc, NRL2_DPMAIF_AP_MISC_SRAM_INIT_SET0, BIT(31)))
			return -ETIMEDOUT;
	}

	WR(misc, NRL2_DPMAIF_AP_MISC_CG_EN, 0x7F);
	WR(ao_ul, NRL2_DPMAIF_AO_UL_AP_L1TIMR0,
	   BIT(9) | BIT(10) | BIT(15) | BIT(16) | BIT(24));
	WR(misc, NRL2_DPMAIF_AP_MISC_CODA_VER, 0xFF);
	return 0;
}

static void hw_intr_init(struct dpmaif *d)
{
	WR(misc, DPMAIF_PD_AP_UL_L2TISAR0, 0xFFFFFFFF);
	WR(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMCR0, AP_UL_L2INTR_En_Msk);
	WR(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMSR0, ~(AP_UL_L2INTR_En_Msk));

	WR(misc, DPMAIF_PD_AP_DL_L2TISAR0, 0xFFFFFFFF);
	WR(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMCR0, AP_DL_L2INTR_LRO_En_Msk);
	WR(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMSR0, ~(AP_DL_L2INTR_LRO_En_Msk));

	WR(misc, NRL2_DPMAIF_AP_MISC_AP_IP_BUSY, 0xFFFFFFFF);
	WR(ao_ul, NRL2_DPMAIF_AO_UL_AP_DL_UL_IP_BUSY_MASK, 0);

	/* AP power/wakeup controls (infracfg_ao) */
	RMW(infra_ao, INFRA_DPMAIF_CTRL_REG, BIT(13), DPMAIF_IP_BUSY_MASK & ~BIT(13));

	dev_info(d->dev, "irq masks: dl=%#x ul=%#x\n",
		 RD(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMR0),
		 RD(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMR0));
}

static void set_timeout_table(void __iomem *base, u32 off)
{
	u32 i, v = DPMAIF_LRO_TIMEOUT_THRES_DF;

	for (i = 0; i < DPMAIF_HPC_MAX_TOTAL_NUM / 2; i++)
		writel(v | (v << 16), base + off + 4 * i);
}

static void hw_hpc_init(struct dpmaif *d)
{
	WR(ao_dl_sram, NRL2_DPMAIF_AO_DL_HPC_CNTL,
	   (DPMAIF_HPC_LRO_PATH_DF & 3) | ((DPMAIF_HPC_ADD_MODE_DF & 3) << 2) |
	   ((DPMAIF_HASH_PRIME_DF & 0xf) << 4) | (16 << 8));
	WR(ao_dl_sram, NRL2_DPMAIF_AO_DL_LRO_AGG_CFG,
	   (DPMAIF_AGG_MAX_LEN_DF & 0xffff) |
	   ((DPMAIF_AGG_TBL_ENT_NUM_DF & 0xffff) << 16));
	WR(ao_dl, NRL2_DPMAIF_AO_DL_LROPIT_INIT_CON5,
	   DPMAIF_LRO_HASH_BIT_CHOOSE_DF & 7);
	WR(ao_dl_sram, NRL2_DPMAIF_AO_DL_LROPIT_TIMEOUT0,
	   DPMAIF_MID_TIMEOUT_THRES_DF);
	set_timeout_table(d->ao_dl_sram, NRL2_DPMAIF_AO_DL_LROPIT_TIMEOUT1);
	set_timeout_table(d->ao_dl_sram1, NRL2_DPMAIF_AO_DL_LROPIT_TIMEOUT5);
	WR(ao_dl, NRL2_DPMAIF_AO_DL_LROPIT_TRIG_THRES,
	   DPMAIF_LRO_PRS_THRES_DF & 0x3FFFF);
	RMW(ao_dl_sram1, NRL2_DPMAIF_DL_LRO_AGG_CFG_EXTEND, 0xFFFF,
	    lro ? 0xFFFF : 0);
}

static int hw_rxq_init(struct dpmaif *d, struct rxq *q)
{
	u32 v;

	q->pit_rd = 0;
	q->seq = 0;

	if (q->idx == 0) {
		RMW(ao_dl_sram, DPMAIF_AO_DL_PKTINFO_CONO, DPMAIF_BAT_REMAIN_MINSZ_MSK,
		    ((BAT_REMAIN_MIN_SZ / DPMAIF_BAT_REMAIN_SZ_BASE) << 8) &
		    DPMAIF_BAT_REMAIN_MINSZ_MSK);
		RMW(ao_dl_sram, DPMAIF_AO_DL_PKTINFO_CONO, DPMAIF_BAT_BID_MAXCNT_MSK,
		    (1 << 16) & DPMAIF_BAT_BID_MAXCNT_MSK);
		RMW(ao_dl_sram, DPMAIF_AO_DL_RDY_CHK_THRES, DPMAIF_PKT_ALIGN_MSK,
		    DPMAIF_PKT_ALIGN_EN);
		WR(ao_dl_sram, DPMAIF_AO_DL_PKTINFO_CON1, HW_MTU_SZ);
		RMW(ao_dl_sram, DPMAIF_AO_DL_PKTINFO_CON2, DPMAIF_PIT_CHK_NUM_MSK,
		    (DPMAIF_HW_CHK_PIT_NUM << 24) & DPMAIF_PIT_CHK_NUM_MSK);
		RMW(ao_dl_sram, DPMAIF_AO_DL_PKTINFO_CONO, DPMAIF_CHK_RB_PITNUM_MSK,
		    DPMAIF_HW_CHK_RB_PIT_NUM);
		RMW(pd_dl, NRL2_DPMAIF_DL_BAT_INIT_CON1, 0, BIT(22));
		v = RD(ao_dl_sram, NRL2_DPMAIF_AO_DL_RDY_CHK_THRES);
		WR(ao_dl_sram, DPMAIF_AO_DL_RDY_CHK_THRES, v | BIT(13));
	}

	/* per-queue ("LRO") PIT ring */
	WR(dl_lro, NRL2_DPMAIF_DL_LROPIT_INIT_CON0, lower_32_bits(q->pit_dma));
	RMW(dl_lro, NRL2_DPMAIF_DL_LROPIT_INIT_CON1,
	    DPMAIF_PIT_ADDRH_MSK | DPMAIF_PIT_SIZE_MSK,
	    ((u32)(q->pit_dma >> 8) & DPMAIF_PIT_ADDRH_MSK) |
	    (PIT_CNT & DPMAIF_PIT_SIZE_MSK));
	RMW(dl_lro, NRL2_DPMAIF_DL_LROPIT_INIT_CON3, 0, DPMAIF_LROPIT_EN_MSK);
	if (q->idx == 0)
		RMW(ao_dl_sram, NRL2_DPMAIF_AO_DL_PIT_SEQ_END,
		    DPMAIF_LRO_PIT0_CHK_NUM_MASK,
		    (0xFF << DPMAIF_LRO_PIT0_CHK_NUM_OFS) & DPMAIF_LRO_PIT0_CHK_NUM_MASK);
	else
		RMW(ao_dl_sram, NRL2_DPMAIF_AO_DL_PIT_SEQ_END,
		    DPMAIF_LRO_PIT1_CHK_NUM_MASK,
		    (0xFFu << DPMAIF_LRO_PIT1_CHK_NUM_OFS) & DPMAIF_LRO_PIT1_CHK_NUM_MASK);

	if (POLL_CLR(dl_lro, NRL2_DPMAIF_DL_LROPIT_INIT, DPMAIF_DL_PIT_INIT_NOT_READY))
		return -ETIMEDOUT;
	WR(dl_lro, NRL2_DPMAIF_DL_LROPIT_INIT, DPMAIF_DL_PIT_INIT_ALLSET |
	   (q->idx << DPMAIF_LROPIT_CHAN_OFS) | DPMAIF_DL_PIT_INIT_EN);
	return POLL_CLR(dl_lro, NRL2_DPMAIF_DL_LROPIT_INIT, DPMAIF_DL_PIT_INIT_NOT_READY);
}

static int hw_bat_cmd(struct dpmaif *d, u32 cmd)
{
	if (POLL_CLR(pd_dl, DPMAIF_PD_DL_BAT_INIT, DPMAIF_DL_BAT_INIT_NOT_READY))
		return -ETIMEDOUT;
	WR(pd_dl, DPMAIF_PD_DL_BAT_INIT, cmd);
	return POLL_CLR(pd_dl, DPMAIF_PD_DL_BAT_INIT, DPMAIF_DL_BAT_INIT_NOT_READY);
}

static int hw_bat_ring(struct dpmaif *d, dma_addr_t dma, bool frg)
{
	WR(pd_dl, DPMAIF_PD_DL_BAT_INIT_CON0, lower_32_bits(dma));
	WR(pd_dl, DPMAIF_PD_DL_BAT_INIT_CON3, upper_32_bits(dma));
	RMW(pd_dl, DPMAIF_PD_DL_BAT_INIT_CON1, DPMAIF_BAT_SIZE_MSK, BAT_CNT);
	RMW(pd_dl, DPMAIF_PD_DL_BAT_INIT_CON1, DPMAIF_BAT_EN_MSK, 0);
	return hw_bat_cmd(d, DPMAIF_DL_BAT_INIT_ALLSET | DPMAIF_DL_BAT_INIT_EN |
			  (frg ? DPMAIF_DL_BAT_FRG_INIT : 0));
}

static int hw_bat_init(struct dpmaif *d)
{
	RMW(ao_dl_sram, DPMAIF_AO_DL_PKTINFO_CON2, DPMAIF_BAT_BUF_SZ_MSK,
	    ((PKT_BUF_SZ / DPMAIF_BAT_BUFFER_SZ_BASE) << 8) & DPMAIF_BAT_BUF_SZ_MSK);
	RMW(ao_dl_sram, DPMAIF_AO_DL_PKTINFO_CON2, DPMAIF_BAT_RSV_LEN_MSK, 0);
	RMW(ao_dl_sram, DPMAIF_AO_DL_RDY_CHK_THRES, DPMAIF_BAT_CHECK_THRES_MSK,
	    (DPMAIF_HW_CHK_BAT_NUM << 16) & DPMAIF_BAT_CHECK_THRES_MSK);
	if (hw_bat_ring(d, d->bat_dma, false))
		return -ETIMEDOUT;

	RMW(ao_dl_sram, DPMAIF_AO_DL_RDY_CHK_FRG_THRES,
	    DPMAIF_FRG_BAT_BUF_FEATURE_ON_MSK, DPMAIF_FRG_BAT_BUF_FEATURE_EN);
	RMW(ao_dl_sram, DPMAIF_AO_DL_RDY_CHK_FRG_THRES, DPMAIF_FRG_BAT_BUF_SZ_MSK,
	    ((FRG_BUF_SZ / DPMAIF_FRG_BAT_BUFFER_SZ_BASE) << 8) & DPMAIF_FRG_BAT_BUF_SZ_MSK);
	RMW(ao_dl_sram, DPMAIF_AO_DL_RDY_CHK_FRG_THRES, DPMAIF_FRG_CHECK_THRES_MSK,
	    DPMAIF_HW_CHK_FRG_NUM & DPMAIF_FRG_CHECK_THRES_MSK);
	if (hw_bat_ring(d, d->fbat_dma, true))
		return -ETIMEDOUT;

	RMW(ao_dl_sram, DPMAIF_AO_DL_RDY_CHK_THRES, 0, DPMAIF_CHKSUM_ON_MSK);
	return 0;
}

static int hw_bat_add(struct dpmaif *d, u32 cnt, bool frg)
{
	if (POLL_CLR(pd_dl, DPMAIF_PD_DL_BAT_ADD, DPMAIF_DL_ADD_NOT_READY))
		return -ETIMEDOUT;
	WR(pd_dl, DPMAIF_PD_DL_BAT_ADD, (cnt & 0xFFFF) | DPMAIF_DL_ADD_UPDATE |
	   (frg ? DPMAIF_DL_BAT_FRG_ADD : 0));
	return 0;
}

static int hw_bat_enable(struct dpmaif *d, bool frg, bool enable)
{
	RMW(pd_dl, DPMAIF_PD_DL_BAT_INIT_CON1, DPMAIF_BAT_EN_MSK,
	    enable ? DPMAIF_BAT_EN_MSK : 0);
	return hw_bat_cmd(d, DPMAIF_DL_BAT_INIT_EN |
			  (frg ? DPMAIF_DL_BAT_FRG_INIT : 0));
}

static void hw_txq_init(struct dpmaif *d, int i)
{
	struct txq *q = &d->txq[i];

	RMW(ao_ul_sram, DPMAIF_UL_DRBSIZE_ADDRH_n(i), DPMAIF_DRB_SIZE_MSK,
	    (DRB_CNT * sizeof(struct drb_pd) / 4) & DPMAIF_DRB_SIZE_MSK);
	WR(ao_ul_sram, DPMAIF_ULQSAR_n(i), lower_32_bits(q->drb_dma));
	WR(ao_ul_sram, DPMAIF_UL_DRBSIZE_ADDRH_n_1(i), upper_32_bits(q->drb_dma));
	RMW(ao_ul, NRL2_DPMAIF_AO_UL_CHNL_ARB0, 0, BIT(i));		/* ready */
	RMW(ao_ul, NRL2_DPMAIF_AO_UL_CHNL_ARB0, 0, BIT(i + 8));	/* arbitrate */
}

static int hw_init_done(struct dpmaif *d)
{
	RMW(misc, NRL2_DPMAIF_AP_MISC_OVERWRITE_CFG, 0, DPMAIF_SRAM_SYNC_MASK);
	if (POLL_CLR(misc, NRL2_DPMAIF_AP_MISC_OVERWRITE_CFG, DPMAIF_SRAM_SYNC_MASK))
		return -ETIMEDOUT;
	WR(ao_ul, NRL2_DPMAIF_AO_UL_INIT_SET, DPMAIF_UL_INIT_DONE_MASK);
	WR(ao_dl, NRL2_DPMAIF_AO_DL_INIT_SET, DPMAIF_DL_INIT_DONE_MASK);
	return 0;
}

static void hw_clear_ip_busy(struct dpmaif *d)
{
	u32 v = RD(misc, DPMAIF_PD_AP_IP_BUSY);

	if (v)
		WR(misc, DPMAIF_PD_AP_IP_BUSY, v);
}

/* drv3_hw_reset_v1_1 */
static void hw_reset(struct dpmaif *d)
{
	writel(BIT(30), d->ifr_ao_mem + 0xC28);		/* glitch protect on */
	udelay(500);
	writel(BIT(6), d->ifr_pd + 0xF14);		/* PD reset */
	udelay(500);
	writel(BIT(4), d->ifr_ao_mem + 0xF14);		/* AO reset */
	udelay(500);
	writel(BIT(4), d->ifr_ao_mem + 0xF18);
	udelay(500);
	writel(BIT(6), d->ifr_pd + 0xF18);
	udelay(500);
}

/* ------------------------------------------------------------ RX buffers */

static void bat_refill(struct dpmaif *d, bool initial, u32 *npkt, u32 *nfrg)
{
	u32 n = 0, f = 0;

	spin_lock_bh(&d->bat_lock);
	for (;;) {
		u32 wr = d->bat_wr, next = (wr + 1) % BAT_CNT;
		struct rx_buf *b = &d->rxb[wr];
		struct sk_buff *skb;

		if (b->skb || d->rxb[next].skb)
			break;
		skb = __netdev_alloc_skb(d->napi_dev, PKT_BUF_SZ, GFP_ATOMIC);
		if (!skb)
			break;
		b->dma = dma_map_single(d->dev, skb->data, PKT_BUF_SZ, DMA_FROM_DEVICE);
		if (dma_mapping_error(d->dev, b->dma)) {
			dev_kfree_skb_any(skb);
			break;
		}
		b->skb = skb;
		d->bat[wr].p_buffer_addr = lower_32_bits(b->dma);
		d->bat[wr].addr_ext = upper_32_bits(b->dma) & 0xFF;
		d->bat_wr = next;
		n++;
	}
	for (;;) {
		u32 wr = d->fbat_wr, next = (wr + 1) % BAT_CNT;
		struct frg_buf *b = &d->frgb[wr];
		void *va;

		if (b->va || d->frgb[next].va)
			break;
		va = netdev_alloc_frag(FRG_BUF_SZ);
		if (!va)
			break;
		b->dma = dma_map_single(d->dev, va, FRG_BUF_SZ, DMA_FROM_DEVICE);
		if (dma_mapping_error(d->dev, b->dma)) {
			skb_free_frag(va);
			break;
		}
		b->va = va;
		d->fbat[wr].p_buffer_addr = lower_32_bits(b->dma);
		d->fbat[wr].addr_ext = upper_32_bits(b->dma) & 0xFF;
		d->fbat_wr = next;
		f++;
	}
	if (!initial) {
		wmb();	/* descriptors before doorbell */
		if (f)
			hw_bat_add(d, f, true);
		if (n)
			hw_bat_add(d, n, false);
	}
	spin_unlock_bh(&d->bat_lock);

	if (npkt)
		*npkt = n;
	if (nfrg)
		*nfrg = f;
}

/* ------------------------------------------------------------------- RX */

static void rx_deliver(struct rxq *q)
{
	struct dpmaif *d = q->d;
	struct sk_buff *skb = q->head;
	struct net_device *dev = NULL;

	q->head = NULL;
	if (!skb)
		return;

	rcu_read_lock();
	if (q->chan < NUM_LINKS)
		dev = rcu_dereference(d->links[q->chan]);
	if (q->dp || !dev || !netif_running(dev) || !skb->len) {
		if (dev)
			dev->stats.rx_dropped++;
		else
			dev_info_ratelimited(d->dev, "rx: no link for channel %u (len %u)\n",
					     q->chan, skb->len);
		q->drops++;
		dev_kfree_skb_any(skb);
		goto out;
	}

	skb->dev = dev;
	skb->protocol = (skb->data[0] >> 4) == 6 ? htons(ETH_P_IPV6) : htons(ETH_P_IP);
	skb->ip_summed = q->csum == 0 ? CHECKSUM_UNNECESSARY : CHECKSUM_NONE;
	skb_reset_mac_header(skb);
	skb_reset_network_header(skb);
	dev->stats.rx_packets++;
	dev->stats.rx_bytes += skb->len;
	q->pkts++;
	napi_gro_receive(&q->napi, skb);
out:
	rcu_read_unlock();
}

static void rx_one(struct rxq *q, const struct pit_normal *p)
{
	struct dpmaif *d = q->d;
	u32 bid;

	if (p->packet_type) {			/* message PIT: starts a packet */
		const struct pit_msg *m = (const void *)p;

		if (q->head) {
			dev_kfree_skb_any(q->head);
			q->head = NULL;
		}
		q->chan = m->channel_id;
		q->csum = m->check_sum;
		q->dp = m->dp;
		return;
	}

	bid = p->buffer_id | (p->h_bid << 13);
	if (bid >= BAT_CNT) {
		dev_err_ratelimited(d->dev, "rx: bad buffer id %u\n", bid);
		return;
	}

	if (!p->buffer_type) {			/* linear buffer */
		struct rx_buf *b = &d->rxb[bid];
		struct sk_buff *skb = b->skb;
		u32 hof = p->header_offset << 2;

		if (!skb) {
			dev_err_ratelimited(d->dev, "rx: empty slot %u\n", bid);
			return;
		}
		dma_unmap_single(d->dev, b->dma, PKT_BUF_SZ, DMA_FROM_DEVICE);
		if (p->data_len + hof > PKT_BUF_SZ) {
			dev_err_ratelimited(d->dev, "rx: bad length %u+%u\n",
					    p->data_len, hof);
			dev_kfree_skb_any(skb);
			b->skb = NULL;
			return;
		}
		skb_put(skb, p->data_len + hof);
		smp_store_release(&b->skb, NULL);

		if (!q->head) {
			q->head = skb;
		} else {		/* aggregated segment (lro=1 only) */
			struct sk_buff *head = q->head, **tail;

			skb_pull(skb, hof);
			tail = &skb_shinfo(head)->frag_list;
			while (*tail)
				tail = &(*tail)->next;
			*tail = skb;
			head->len += skb->len;
			head->data_len += skb->len;
			head->truesize += skb->truesize;
			if ((head->data[0] >> 4) == 4) {
				struct iphdr *ip = (void *)head->data;

				ip->tot_len = htons(head->len);
				ip->check = 0;
				ip->check = ip_fast_csum(ip, ip->ihl);
			} else {
				struct ipv6hdr *ip6 = (void *)head->data;

				ip6->payload_len = htons(head->len - sizeof(*ip6));
			}
		}
	} else {				/* fragment buffer */
		struct frg_buf *b = &d->frgb[bid];
		struct page *page;
		void *va = b->va;

		if (!va) {
			dev_err_ratelimited(d->dev, "rx: empty frag slot %u\n", bid);
			return;
		}
		dma_unmap_single(d->dev, b->dma, FRG_BUF_SZ, DMA_FROM_DEVICE);
		smp_store_release(&b->va, NULL);
		if (!q->head || p->data_len > FRG_BUF_SZ ||
		    skb_shinfo(q->head)->nr_frags >= MAX_SKB_FRAGS) {
			skb_free_frag(va);
			return;
		}
		page = virt_to_head_page(va);
		skb_add_rx_frag(q->head, skb_shinfo(q->head)->nr_frags, page,
				va - page_address(page), p->data_len, FRG_BUF_SZ);
	}

	if (!p->c_bit)
		rx_deliver(q);
}

static u32 rx_hw_wr(struct rxq *q)
{
	struct dpmaif *d = q->d;

	return RD(ao_dl_sram, q->idx ? NRL2_DPMAIF_AO_DL_LRO_STA13 :
		  NRL2_DPMAIF_AO_DL_LRO_STA5) & DPMAIF_DL_PIT_WRIDX_MSK;
}

static void rx_pit_release(struct rxq *q, u32 cnt)
{
	struct dpmaif *d = q->d;

	if (POLL_CLR(dl_lro, NRL2_DPMAIF_DL_LROPIT_ADD, DPMAIF_DL_ADD_NOT_READY))
		return;
	WR(dl_lro, NRL2_DPMAIF_DL_LROPIT_ADD, (cnt & 0x3FFFF) | DPMAIF_DL_ADD_UPDATE |
	   (q->idx ? DPMAIF_ADD_LRO_PIT_CHAN_OFS : 0));
}

#define PIT_SEQ_MAX	0xFE	/* the hardware counts 0..254, not a full byte */

static DEFINE_SPINLOCK(pit_add_lock);

static int rx_poll(struct napi_struct *napi, int budget)
{
	struct rxq *q = container_of(napi, struct rxq, napi);
	struct dpmaif *d = q->d;
	u32 wr = rx_hw_wr(q);
	int done = 0;

	while (q->pit_rd != wr && done < budget) {
		struct pit_normal p;

		dma_rmb();
		p = q->pit[q->pit_rd];
		/* message and data PITs carry the sequence in the same place */
		if (p.pit_seq != q->seq) {
			q->seq_err++;
			dev_warn_ratelimited(d->dev, "rxq%d: pit seq %u, want %u at %u (hw at %u, limit %#x): %*ph\n",
					     q->idx, p.pit_seq, q->seq, q->pit_rd, wr,
					     RD(ao_dl_sram, NRL2_DPMAIF_AO_DL_PIT_SEQ_END),
					     (int)sizeof(p), &p);
			break;
		}
		q->seq = q->seq == PIT_SEQ_MAX ? 0 : q->seq + 1;
		rx_one(q, &p);
		q->pit_rd = (q->pit_rd + 1) % PIT_CNT;
		done++;
	}

	if (done) {
		spin_lock(&pit_add_lock);
		rx_pit_release(q, done);
		spin_unlock(&pit_add_lock);
		bat_refill(d, false, NULL, NULL);
	}
	WR(misc, DPMAIF_PD_AP_DL_L2TISAR0,
	   q->idx ? DP_DL_INT_LRO1_QDONE_SET : DP_DL_INT_LRO0_QDONE_SET);

	if (done >= budget)
		return budget;
	if (rx_hw_wr(q) != q->pit_rd && done)
		return budget;

	if (napi_complete_done(napi, done)) {
		hw_clear_ip_busy(d);
		WR(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMCR0,
		   q->idx ? DPMAIF_DL_INT_LRO1_QDONE_MSK : DPMAIF_DL_INT_LRO0_QDONE_MSK);
	}
	return done;
}

/* ------------------------------------------------------------------- TX */

static u32 tx_free(const struct txq *q)
{
	return (q->rel + DRB_CNT - q->wr - 1) % DRB_CNT;
}

static u32 tx_hw_rd(struct dpmaif *d, int i)
{
	/* index is reported in 4-byte words, a DRB is 8 bytes */
	return (RD(ao_ul_sram, DPMAIF_ULQ_STA0_6985_n(i)) >> 16) / 2 % DRB_CNT;
}

static void tx_wake(struct dpmaif *d)
{
	int i;

	rcu_read_lock();
	for (i = 0; i < NUM_LINKS; i++) {
		struct net_device *dev = rcu_dereference(d->links[i]);

		if (dev && netif_queue_stopped(dev))
			netif_wake_queue(dev);
	}
	rcu_read_unlock();
}

static void tx_release(struct dpmaif *d, struct txq *q, u32 rd)
{
	while (q->rel != rd) {
		struct drb_pd *e = &q->drb[q->rel];
		struct tx_buf *b = &q->buf[q->rel];

		if (e->dtyp == DRB_DTYP_PD && b->skb) {
			dma_unmap_single(d->dev, b->dma, b->len, DMA_TO_DEVICE);
			dev_consume_skb_any(b->skb);
		}
		b->skb = NULL;
		q->rel = (q->rel + 1) % DRB_CNT;
	}
}

static int tx_poll(struct napi_struct *napi, int budget)
{
	struct dpmaif *d = container_of(napi, struct dpmaif, tx_napi);
	struct txq *q = &d->txq[0];
	u32 rd = tx_hw_rd(d, 0);

	spin_lock(&d->tx_lock);
	tx_release(d, q, rd);
	spin_unlock(&d->tx_lock);
	if (tx_free(q) > DRB_CNT / 8)
		tx_wake(d);

	WR(misc, DPMAIF_PD_AP_UL_L2TISAR0, DPMAIF_UL_INT_DONE(0));
	if (tx_hw_rd(d, 0) != rd)
		return budget;
	if (napi_complete_done(napi, 0)) {
		hw_clear_ip_busy(d);
		WR(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMCR0, DPMAIF_UL_INT_DONE(0));
	}
	return 0;
}

static netdev_tx_t link_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct link_priv *lp = wwan_netdev_drvpriv(dev);
	struct dpmaif *d = lp->d;
	struct txq *q = &d->txq[0];
	struct drb_msg *msg;
	struct drb_pd *pd;
	struct tx_buf *b;
	dma_addr_t dma;
	u32 len;

	if (skb_linearize(skb) || !skb->len || skb->len > HW_MTU_SZ - 8 ||
	    (skb->ip_summed == CHECKSUM_PARTIAL && skb_checksum_help(skb)))
		goto drop;

	spin_lock_bh(&d->tx_lock);
	if (tx_free(q) < 2) {
		netif_stop_queue(dev);
		spin_unlock_bh(&d->tx_lock);
		return NETDEV_TX_BUSY;
	}
	len = skb->len;
	dma = dma_map_single(d->dev, skb->data, len, DMA_TO_DEVICE);
	if (dma_mapping_error(d->dev, dma)) {
		spin_unlock_bh(&d->tx_lock);
		goto drop;
	}

	msg = (struct drb_msg *)&q->drb[q->wr];
	*msg = (struct drb_msg){
		.dtyp = DRB_DTYP_MSG, .c_bit = 1, .packet_len = len,
		.channel_id = lp->chan,
	};
	q->buf[q->wr].skb = NULL;
	q->wr = (q->wr + 1) % DRB_CNT;

	pd = &q->drb[q->wr];
	*pd = (struct drb_pd){
		.dtyp = DRB_DTYP_PD, .c_bit = 0, .data_len = len,
		.addr_ext = upper_32_bits(dma) & 0xFF,
		.p_data_addr = lower_32_bits(dma),
	};
	b = &q->buf[q->wr];
	b->skb = skb;
	b->dma = dma;
	b->len = len;
	q->wr = (q->wr + 1) % DRB_CNT;

	dev->stats.tx_packets++;
	dev->stats.tx_bytes += len;

	wmb();	/* descriptors before doorbell */
	if (!POLL_CLR(pd_ul, DPMAIF_ULQ_ADD_DESC_CH_n(0), DPMAIF_UL_ADD_NOT_READY))
		WR(pd_ul, DPMAIF_ULQ_ADD_DESC_CH_n(0),
		   (2 * 2) | DPMAIF_UL_ADD_UPDATE);	/* count in words */
	spin_unlock_bh(&d->tx_lock);
	return NETDEV_TX_OK;
drop:
	dev->stats.tx_dropped++;
	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

/* ------------------------------------------------------------------ IRQ */

/* DL mask register bits and status bits are laid out differently */
static u32 rx_mask_to_sts(u32 m)
{
	return (m & 0xff) | ((m >> 8 & 1) << 13) | ((m >> 9 & 1) << 14) |
	       ((m >> 10 & 1) << 8) | ((m >> 11 & 1) << 9) | ((m >> 12 & 1) << 10);
}

static irqreturn_t dpmaif_isr0(int irq, void *data)
{
	struct dpmaif *d = data;
	u32 rx = RD(misc, DPMAIF_PD_AP_DL_L2TISAR0);
	u32 rxm = RD(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMR0);
	u32 tx = RD(misc, DPMAIF_PD_AP_UL_L2TISAR0);
	u32 txm = RD(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMR0);

	hw_clear_ip_busy(d);

	tx &= ~txm;
	if (tx) {
		WR(misc, DPMAIF_PD_AP_UL_L2TISAR0, tx);
		if (tx & DPMAIF_UL_INT_ERR_MSK)
			dev_err_ratelimited(d->dev, "ul error %#x\n", tx);
		if (tx & DPMAIF_UL_INT_DONE(0)) {
			WR(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMSR0, DPMAIF_UL_INT_DONE(0));
			napi_schedule(&d->tx_napi);
		} else if (tx & DPMAIF_UL_INT_MD_PWR_NOTREADY_MSK) {
			WR(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMSR0,
			   DPMAIF_UL_INT_MD_PWR_NOTREADY_MSK);
		}
	}

	rx &= ~(rx_mask_to_sts(rxm) | DP_DL_INT_LRO1_QDONE_SET);
	if (rx) {
		if (rx & AP_DL_L2INTR_ERR_En_Msk)
			dev_err_ratelimited(d->dev, "dl error %#x\n", rx);
		WR(misc, DPMAIF_PD_AP_DL_L2TISAR0, rx);
		if (rx & DP_DL_INT_LRO0_QDONE_SET) {
			WR(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMSR0,
			   DPMAIF_DL_INT_LRO0_QDONE_MSK);
			napi_schedule(&d->rxq[0].napi);
		}
	}
	return IRQ_HANDLED;
}

static irqreturn_t dpmaif_isr1(int irq, void *data)
{
	struct dpmaif *d = data;
	u32 rx = RD(misc, DPMAIF_PD_AP_DL_L2TISAR0);

	hw_clear_ip_busy(d);
	if (rx & DP_DL_INT_LRO1_QDONE_SET) {
		WR(misc, DPMAIF_PD_AP_DL_L2TISAR0, DP_DL_INT_LRO1_QDONE_SET);
		WR(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMSR0, DPMAIF_DL_INT_LRO1_QDONE_MSK);
		napi_schedule(&d->rxq[1].napi);
	}
	return IRQ_HANDLED;
}

static int dpmaif_map_irq(u32 spi)
{
	struct of_phandle_args a = { };
	int virq;

	a.np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	if (!a.np)
		return -ENODEV;
	a.args_count = 4;	/* type, number, flags, partition */
	a.args[0] = 0;
	a.args[1] = spi;
	a.args[2] = IRQ_TYPE_LEVEL_HIGH;
	virq = irq_create_of_mapping(&a);
	of_node_put(a.np);
	return virq ? virq : -EINVAL;
}

/* ----------------------------------------------------------------- WWAN */

static int link_open(struct net_device *dev)
{
	netif_start_queue(dev);
	return 0;
}

static int link_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	return 0;
}

static const struct net_device_ops link_netdev_ops = {
	.ndo_open = link_open,
	.ndo_stop = link_stop,
	.ndo_start_xmit = link_xmit,
};

static void link_setup(struct net_device *dev)
{
	dev->netdev_ops = &link_netdev_ops;
	dev->type = ARPHRD_NONE;
	dev->hard_header_len = 0;
	dev->addr_len = 0;
	dev->flags = IFF_POINTOPOINT | IFF_NOARP;
	dev->mtu = ETH_DATA_LEN;
	dev->min_mtu = ETH_MIN_MTU;
	dev->max_mtu = 3000;
	dev->tx_queue_len = 1000;
}

static int link_new(void *ctx, struct net_device *dev, u32 if_id,
		    struct netlink_ext_ack *extack)
{
	struct link_priv *lp = wwan_netdev_drvpriv(dev);
	struct dpmaif *d = ctx;
	int ret;

	if (if_id >= NUM_LINKS)
		return -EINVAL;
	if (rtnl_dereference(d->links[if_id]))
		return -EBUSY;
	lp->d = d;
	lp->chan = if_id;
	dev->dev_port = if_id;	/* lets user space match the link number the modem names */
	ret = register_netdevice(dev);
	if (ret)
		return ret;
	rcu_assign_pointer(d->links[if_id], dev);
	return 0;
}

static void link_del(void *ctx, struct net_device *dev, struct list_head *head)
{
	struct link_priv *lp = wwan_netdev_drvpriv(dev);
	struct dpmaif *d = ctx;

	RCU_INIT_POINTER(d->links[lp->chan], NULL);
	unregister_netdevice_queue(dev, head);
}

/* the modem puts the internet connection on link 1 ("+EIF: 101") */
#define DEFAULT_LINK 1

static const struct wwan_ops dpmaif_wwan_ops = {
	.priv_size = sizeof(struct link_priv),
	.setup = link_setup,
	.newlink = link_new,
	.dellink = link_del,
};

/* AT port: bytes travel over the CCIF "ttyC0" channel, owned by the CCIF module */
static DEFINE_MUTEX(at_lock);
static struct wwan_port *at_port;
static mt6993_at_tx_t at_tx;
static void *at_ctx;

static int at_start(struct wwan_port *port)
{
	return 0;
}

static void at_stop(struct wwan_port *port)
{
}

static int at_port_tx(struct wwan_port *port, struct sk_buff *skb)
{
	int ret;

	if (skb_linearize(skb))
		return -ENOMEM;
	ret = at_tx(skb->data, skb->len, at_ctx);
	if (!ret)
		consume_skb(skb);
	return ret;
}

static const struct wwan_port_ops at_port_ops = {
	.start = at_start,
	.stop = at_stop,
	.tx_blocking = at_port_tx,
	.tx = at_port_tx,
};

int mt6993_wwan_at_attach(mt6993_at_tx_t tx, void *ctx)
{
	static struct wwan_port_caps caps = { .frag_len = 2048, .headroom_len = 0 };
	struct wwan_port *port;
	int ret = 0;

	mutex_lock(&at_lock);
	if (!g_d || at_port) {
		ret = -EBUSY;
		goto out;
	}
	at_tx = tx;
	at_ctx = ctx;
	port = wwan_create_port(g_d->dev, WWAN_PORT_AT, &at_port_ops, &caps, g_d);
	if (IS_ERR(port))
		ret = PTR_ERR(port);
	else
		WRITE_ONCE(at_port, port);
out:
	mutex_unlock(&at_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(mt6993_wwan_at_attach);

void mt6993_wwan_at_detach(void)
{
	mutex_lock(&at_lock);
	if (at_port) {
		wwan_remove_port(at_port);
		at_port = NULL;
	}
	mutex_unlock(&at_lock);
}
EXPORT_SYMBOL_GPL(mt6993_wwan_at_detach);

/* May be called from the CCIF receive context; must not sleep. */
void mt6993_wwan_at_rx(const void *buf, size_t len)
{
	struct wwan_port *port = READ_ONCE(at_port);
	struct sk_buff *skb;

	if (!port || !len)
		return;
	skb = alloc_skb(len, GFP_ATOMIC);
	if (!skb)
		return;
	skb_put_data(skb, buf, len);
	wwan_port_rx(port, skb);
}
EXPORT_SYMBOL_GPL(mt6993_wwan_at_rx);

/* ------------------------------------------------------------ lifecycle */

static ssize_t stats_read(struct device *dev, struct device_attribute *a, char *buf)
{
	struct dpmaif *d = dev_get_drvdata(dev);
	int i, n = 0;

	for (i = 0; i < RXQ_NUM; i++)
		n += sysfs_emit_at(buf, n, "rxq%d rd=%u wr=%u pkts=%lu drops=%lu seq_err=%lu\n",
				   i, d->rxq[i].pit_rd, rx_hw_wr(&d->rxq[i]),
				   d->rxq[i].pkts, d->rxq[i].drops, d->rxq[i].seq_err);
	n += sysfs_emit_at(buf, n, "txq0 wr=%u rel=%u hw_rd=%u\n", d->txq[0].wr,
			   d->txq[0].rel, tx_hw_rd(d, 0));
	n += sysfs_emit_at(buf, n, "bat wr=%u frg wr=%u\n", d->bat_wr, d->fbat_wr);
	n += sysfs_emit_at(buf, n, "dl isr=%#x mask=%#x ul isr=%#x mask=%#x\n",
			   RD(misc, DPMAIF_PD_AP_DL_L2TISAR0),
			   RD(ao_ul, NRL2_DPMAIF_AO_UL_APDL_L2TIMR0),
			   RD(misc, DPMAIF_PD_AP_UL_L2TISAR0),
			   RD(ao_ul, NRL2_DPMAIF_AO_UL_AP_L2TIMR0));
	return n;
}
static DEVICE_ATTR(stats, 0444, stats_read, NULL);

static void free_rings(struct dpmaif *d)
{
	int i;

	for (i = 0; d->rxb && i < BAT_CNT; i++)
		if (d->rxb[i].skb) {
			dma_unmap_single(d->dev, d->rxb[i].dma, PKT_BUF_SZ, DMA_FROM_DEVICE);
			dev_kfree_skb_any(d->rxb[i].skb);
		}
	for (i = 0; d->frgb && i < BAT_CNT; i++)
		if (d->frgb[i].va) {
			dma_unmap_single(d->dev, d->frgb[i].dma, FRG_BUF_SZ, DMA_FROM_DEVICE);
			skb_free_frag(d->frgb[i].va);
		}
	for (i = 0; i < TXQ_NUM; i++) {
		if (d->txq[i].buf && d->txq[i].drb)
			tx_release(d, &d->txq[i], d->txq[i].wr);
		kvfree(d->txq[i].buf);
	}
	for (i = 0; i < RXQ_NUM; i++)
		if (d->rxq[i].head)
			dev_kfree_skb_any(d->rxq[i].head);
	kvfree(d->rxb);
	kvfree(d->frgb);
	/* coherent rings are device-managed */
}

static int alloc_rings(struct dpmaif *d)
{
	int i;

	d->bat = dmam_alloc_coherent(d->dev, BAT_CNT * sizeof(*d->bat), &d->bat_dma, GFP_KERNEL);
	d->fbat = dmam_alloc_coherent(d->dev, BAT_CNT * sizeof(*d->fbat), &d->fbat_dma, GFP_KERNEL);
	d->rxb = kvcalloc(BAT_CNT, sizeof(*d->rxb), GFP_KERNEL);
	d->frgb = kvcalloc(BAT_CNT, sizeof(*d->frgb), GFP_KERNEL);
	if (!d->bat || !d->fbat || !d->rxb || !d->frgb)
		return -ENOMEM;
	for (i = 0; i < RXQ_NUM; i++) {
		d->rxq[i].d = d;
		d->rxq[i].idx = i;
		d->rxq[i].pit = dmam_alloc_coherent(d->dev, PIT_CNT * sizeof(struct pit_normal),
						    &d->rxq[i].pit_dma, GFP_KERNEL);
		if (!d->rxq[i].pit)
			return -ENOMEM;
	}
	for (i = 0; i < TXQ_NUM; i++) {
		d->txq[i].drb = dmam_alloc_coherent(d->dev, DRB_CNT * sizeof(struct drb_pd),
						    &d->txq[i].drb_dma, GFP_KERNEL);
		d->txq[i].buf = kvcalloc(DRB_CNT, sizeof(struct tx_buf), GFP_KERNEL);
		if (!d->txq[i].drb || !d->txq[i].buf)
			return -ENOMEM;
	}
	return 0;
}

static int hw_start(struct dpmaif *d)
{
	u32 npkt, nfrg;
	int i, ret;

	ret = hw_common_init(d);
	if (ret)
		return ret;
	hw_intr_init(d);
	hw_hpc_init(d);
	for (i = 0; i < RXQ_NUM; i++) {
		ret = hw_rxq_init(d, &d->rxq[i]);
		if (ret)
			return ret;
	}
	ret = hw_bat_init(d);
	if (ret)
		return ret;
	bat_refill(d, true, &npkt, &nfrg);
	dev_info(d->dev, "rx buffers: %u + %u frag\n", npkt, nfrg);
	wmb();
	if (hw_bat_add(d, nfrg, true) || hw_bat_add(d, npkt, false) ||
	    hw_bat_enable(d, true, true) || hw_bat_enable(d, false, true))
		return -ETIMEDOUT;
	for (i = 0; i < TXQ_NUM; i++)
		hw_txq_init(d, i);
	ret = hw_init_done(d);
	if (ret)
		return ret;
	hw_clear_ip_busy(d);
	return 0;
}

static void __iomem *map(struct device *dev, phys_addr_t pa)
{
	return devm_ioremap(dev, pa, 0x1000);
}

static int dpmaif_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct dpmaif *d;
	int i, ret;

	ret = dma_coerce_mask_and_coherent(dev, DMA_BIT_MASK(40));
	if (ret)
		return ret;

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->dev = dev;
	platform_set_drvdata(pdev, d);
	spin_lock_init(&d->tx_lock);
	spin_lock_init(&d->bat_lock);

	d->ao_ul = map(dev, AO_UL_PHYS);
	d->pd_ul = map(dev, PD_UL_PHYS);
	d->md_misc = map(dev, PD_MD_MISC_PHYS);
	d->sram = map(dev, PD_SRAM_PHYS);
	d->ao_dl_sram1 = map(dev, AO_DL_SRAM1_PHYS);
	d->dl_cfg2 = map(dev, PD_DL_CFG2_PHYS);
	d->infra_ao = map(dev, INFRA_AO_PHYS);
	d->ifr_ao_mem = map(dev, IFR_AO_MEM_PHYS);
	d->ifr_pd = map(dev, IFR_PD_PHYS);
	if (!d->ao_ul || !d->pd_ul || !d->md_misc || !d->sram || !d->ao_dl_sram1 ||
	    !d->dl_cfg2 || !d->infra_ao || !d->ifr_ao_mem || !d->ifr_pd) {
		return -ENOMEM;
	}
	d->ao_dl = d->ao_ul + 0x400;
	d->pd_dl = d->pd_ul + 0x100;
	d->misc = d->pd_ul + 0x400;
	d->dl_lro = d->pd_ul + 0x900;
	d->ao_dl_sram = d->pd_ul + 0xC00;
	d->ao_ul_sram = d->pd_ul + 0xD00;

	d->napi_dev = alloc_netdev_dummy(0);
	if (!d->napi_dev) {
		return -ENOMEM;
	}
	ret = alloc_rings(d);
	if (ret)
		goto err_rings;

	for (i = 0; i < RXQ_NUM; i++) {
		netif_napi_add(d->napi_dev, &d->rxq[i].napi, rx_poll);
		napi_enable(&d->rxq[i].napi);
	}
	netif_napi_add_tx(d->napi_dev, &d->tx_napi, tx_poll);
	napi_enable(&d->tx_napi);

	ret = hw_start(d);
	if (ret)
		goto err_hw;

	d->rxq[0].irq = dpmaif_map_irq(DPMAIF_SPI0);
	d->rxq[1].irq = dpmaif_map_irq(DPMAIF_SPI1);
	if (d->rxq[0].irq < 0 || d->rxq[1].irq < 0) {
		ret = -EINVAL;
		goto err_hw;
	}
	ret = request_irq(d->rxq[0].irq, dpmaif_isr0, 0, "mt6993-dpmaif0", d);
	if (ret)
		goto err_hw;
	ret = request_irq(d->rxq[1].irq, dpmaif_isr1, 0, "mt6993-dpmaif1", d);
	if (ret) {
		free_irq(d->rxq[0].irq, d);
		goto err_hw;
	}

	g_d = d;
	ret = wwan_register_ops(dev, &dpmaif_wwan_ops, d, DEFAULT_LINK);
	if (ret)
		goto err_irq;
	ret = device_create_file(dev, &dev_attr_stats);
	if (ret)
		dev_warn(dev, "no stats file\n");
	dev_info(dev, "data path up\n");
	return 0;

err_irq:
	g_d = NULL;
	free_irq(d->rxq[0].irq, d);
	free_irq(d->rxq[1].irq, d);
err_hw:
	hw_reset(d);
	for (i = 0; i < RXQ_NUM; i++) {
		napi_disable(&d->rxq[i].napi);
		netif_napi_del(&d->rxq[i].napi);
	}
	napi_disable(&d->tx_napi);
	netif_napi_del(&d->tx_napi);
err_rings:
	free_rings(d);
	free_netdev(d->napi_dev);
	return ret;
}

static void dpmaif_remove(struct platform_device *pdev)
{
	struct dpmaif *d = platform_get_drvdata(pdev);
	struct device *dev = d->dev;
	int i;

	device_remove_file(dev, &dev_attr_stats);
	mt6993_wwan_at_detach();
	wwan_unregister_ops(dev);
	g_d = NULL;

	free_irq(d->rxq[0].irq, d);
	free_irq(d->rxq[1].irq, d);
	for (i = 0; i < RXQ_NUM; i++) {
		napi_disable(&d->rxq[i].napi);
		netif_napi_del(&d->rxq[i].napi);
	}
	napi_disable(&d->tx_napi);
	netif_napi_del(&d->tx_napi);

	RMW(ao_ul, NRL2_DPMAIF_AO_UL_CHNL_ARB0, DPMAIF_UL_ALL_QUE_ARB_EN, 0);
	hw_bat_enable(d, false, false);
	hw_bat_enable(d, true, false);
	msleep(20);
	hw_reset(d);

	free_rings(d);
	free_netdev(d->napi_dev);
}

/* There is no device tree node yet, so the module creates its own device. The
 * driver name is what user space (ModemManager) identifies the modem by. */
static struct platform_driver dpmaif_driver = {
	.driver = { .name = "mt6993-dpmaif", .suppress_bind_attrs = true },
	.probe = dpmaif_probe,
	.remove = dpmaif_remove,
};
static struct platform_device *dpmaif_pdev;

static int __init dpmaif_init(void)
{
	int ret = platform_driver_register(&dpmaif_driver);

	if (ret)
		return ret;
	dpmaif_pdev = platform_device_register_simple("mt6993-dpmaif", -1, NULL, 0);
	if (IS_ERR(dpmaif_pdev)) {
		ret = PTR_ERR(dpmaif_pdev);
		goto err_drv;
	}
	if (!platform_get_drvdata(dpmaif_pdev) || !g_d) {	/* probe failed, see the log */
		ret = -ENODEV;
		platform_device_unregister(dpmaif_pdev);
		goto err_drv;
	}
	return 0;
err_drv:
	platform_driver_unregister(&dpmaif_driver);
	return ret;
}

static void __exit dpmaif_exit(void)
{
	platform_device_unregister(dpmaif_pdev);
	platform_driver_unregister(&dpmaif_driver);
}

module_init(dpmaif_init);
module_exit(dpmaif_exit);
MODULE_DESCRIPTION("MT6993 modem data path (DPMAIF) WWAN driver");
MODULE_LICENSE("GPL");
