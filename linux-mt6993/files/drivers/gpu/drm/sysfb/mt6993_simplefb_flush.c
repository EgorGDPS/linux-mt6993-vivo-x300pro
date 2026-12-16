// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 simple-framebuffer command-mode DSI flush bridge.
 *
 * LK leaves the display/OVL power domains, clocks, OVL EXDMA3/4 pipeline,
 * DSC0, MUTEX0 routing, mm_smmu bypass, and DSI0 command mode active across
 * handoff, so framebuffer writes to DRAM reach the NT37708 command-mode OLED
 * panel whenever a single DCS CASET/PASET/RAMWR + MUTEX0 + DSI0 transfer is
 * triggered.
 */

#include <linux/atomic.h>
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/rcupdate.h>
#include <linux/workqueue.h>
#include <asm/barrier.h>

#include "drm_sysfb_helper.h"

#define SCPSYS_MM_PROC_MTCMOS_STA	0x004c
#define SCPSYS_MM_PROC_ON_BIT		BIT(31)

#define MM_HWV_PD_CG_STA0		0x12900
#define MM_HWV_PD_CG_STA1		0x12904
/*
 * mm_infra_ao(31), mm_infra0(29), mm_infra1(30), disp_vcore(18),
 * dis0_a(19), dis0_b(20), dis1_a(21), dis1_b(22), ovl0(23).
 */
#define MM_HWV_DISP_PD0_MASK		0xe3fc0000U
/* dsi_phy0(13) */
#define MM_HWV_DISP_PD1_MASK		BIT(13)

/* OVL EXDMA registers matching LK ddp_ovl_start (+0x04 base) */
#define OVL_EXDMA_CTRL			0x004
#define OVL_EXDMA_TRIG			0x00c
#define OVL_EXDMA_TRIG_COMMIT		BIT(22)
#define OVL_EXDMA_EN			0x014
#define OVL_EXDMA_EN_SET		0x03000001U
#define OVL_EXDMA_EN_CLR		0x04000000U
#define OVL_EXDMA_SHADOW		0x020
#define OVL_EXDMA_SHADOW_VAL		0x00000011U
#define OVL_EXDMA_SRC_SIZE		0x030
#define OVL_EXDMA_FIFO			0x1f4
#define OVL_EXDMA_FIFO_VAL		0xd0000000U
#define OVL_EXDMA_MISC			0x2a0
#define OVL_EXDMA_MISC_VAL		BIT(3)
#define OVL_EXDMA_PITCH			0x2f4
#define OVL_EXDMA_ADDR			0xf40

#define DISP_MUTEX0_EN			0x020

#define DSI_START			0x000
#define DSI_INTEN			0x008
#define DSI_INTSTA			0x00c
#define DSI_INTSTA_BUSY			BIT(31)
#define DSI_CMDQ_SIZE			0x044
#define DSI_CMDQ_HS			BIT(15)
#define DSI_CMD_CON			0x0d0
#define DSI_CMD_CON_VAL			0x00000006U
#define DSI_PHY_LCCON			0x1d0
#define DSI_MEM_CONTI			0x210
#define DSI_MEM_CONTI_VAL		0x00000918U
#define DSI_CMDQ_BASE			0x400

#define MIPI_DCS_SET_COLUMN_ADDR	0x2a
#define MIPI_DCS_SET_PAGE_ADDR		0x2b
#define DSI_CMDQ_DCS_LONG_PKT		0x00053902U
#define DSI_CMDQ_DCS_RAMWR_PKT		0x002c3909U

#define DSI_WAIT_IDLE_US		50000
#define FLUSH_MAX_BURST			8
#define DEFAULT_PANEL_WIDTH		1260
#define DEFAULT_PANEL_HEIGHT		2800

static unsigned int start_guard_us = 10;
module_param(start_guard_us, uint, 0644);
MODULE_PARM_DESC(start_guard_us, "DSI idle recheck delay in us (0 disables, capped at 50)");

static unsigned long late_busy;
module_param(late_busy, ulong, 0444);
MODULE_PARM_DESC(late_busy, "Starts observed idle then busy within the guard interval");

static unsigned int poll_ms;
module_param(poll_ms, uint, 0644);
MODULE_PARM_DESC(poll_ms, "Optional periodic refresh interval in ms (0 = damage-driven)");

struct mt6993_simplefb_flush {
	struct device *dev;
	void __iomem *scpsys;
	void __iomem *mm_hwv;
	void __iomem *dsi0;
	void __iomem *mutex[3];
	void __iomem *exdma[2];
	unsigned int num_exdma;
	u32 width;
	u32 height;
	struct workqueue_struct *wq;
	struct delayed_work dwork;
	atomic_t dirty;
	atomic_t panicking;
	bool hw_lost;
};

static struct mt6993_simplefb_flush __rcu *g_mt6993_flush;
static DEFINE_MUTEX(mt6993_fb_lock);

static inline void mt6993_rmw(void __iomem *reg, u32 clr, u32 set)
{
	u32 val = readl(reg);

	writel((val & ~clr) | set, reg);
}

static bool mt6993_disp_hw_ready(struct mt6993_simplefb_flush *ctx, bool atomic)
{
	u32 scp, pd0, pd1;

	scp = readl(ctx->scpsys + SCPSYS_MM_PROC_MTCMOS_STA);
	if (!(scp & SCPSYS_MM_PROC_ON_BIT)) {
		if (!atomic && !ctx->hw_lost) {
			ctx->hw_lost = true;
			dev_warn(ctx->dev, "mm_proc off (0x%08x), pausing flush\n", scp);
		}
		return false;
	}

	pd0 = readl(ctx->mm_hwv + MM_HWV_PD_CG_STA0);
	pd1 = readl(ctx->mm_hwv + MM_HWV_PD_CG_STA1);
	if ((pd0 & MM_HWV_DISP_PD0_MASK) != MM_HWV_DISP_PD0_MASK ||
	    (pd1 & MM_HWV_DISP_PD1_MASK) != MM_HWV_DISP_PD1_MASK) {
		if (!atomic && !ctx->hw_lost) {
			ctx->hw_lost = true;
			dev_warn(ctx->dev,
				 "display/OVL PD off (pd0=0x%08x pd1=0x%08x), pausing flush\n",
				 pd0, pd1);
		}
		return false;
	}

	ctx->hw_lost = false;
	return true;
}

static int mt6993_dsi_wait_idle(struct mt6993_simplefb_flush *ctx, bool atomic)
{
	u32 status;

	if (atomic)
		return readl_poll_timeout_atomic(ctx->dsi0 + DSI_INTSTA, status,
						 !(status & DSI_INTSTA_BUSY),
						 20, DSI_WAIT_IDLE_US);

	return readl_poll_timeout(ctx->dsi0 + DSI_INTSTA, status,
				  !(status & DSI_INTSTA_BUSY),
				  100, DSI_WAIT_IDLE_US);
}

static int mt6993_dsi_kick(struct mt6993_simplefb_flush *ctx, bool atomic)
{
	void __iomem *dsi0 = ctx->dsi0;
	unsigned int guard = min(READ_ONCE(start_guard_us), 50U);
	u32 val;

	writel(DSI_MEM_CONTI_VAL, dsi0 + DSI_MEM_CONTI);
	val = readl(dsi0 + DSI_START);
	writel(val & ~BIT(0), dsi0 + DSI_START);
	writel(val | BIT(0), dsi0 + DSI_START);

	/*
	 * Drain the start write. An initial idle sample can precede the
	 * hardware asserting BUSY. Keep the command queue and framebuffer
	 * locked until a second sample in that case.
	 */
	if (!atomic && guard && !(readl(dsi0 + DSI_INTSTA) & DSI_INTSTA_BUSY)) {
		udelay(guard);
		if (readl(dsi0 + DSI_INTSTA) & DSI_INTSTA_BUSY)
			WRITE_ONCE(late_busy, READ_ONCE(late_busy) + 1);
	}

	return mt6993_dsi_wait_idle(ctx, atomic);
}

static int mt6993_dsi_send_window_cmd(struct mt6993_simplefb_flush *ctx,
				      u8 cmd, u16 start, u16 end, bool atomic)
{
	u32 pkt1 = cmd |
		   (((u32)(start >> 8) & 0xffU) << 8) |
		   (((u32)start & 0xffU) << 16) |
		   (((u32)(end >> 8) & 0xffU) << 24);
	u32 pkt2 = (u32)end & 0xffU;
	int ret;

	ret = mt6993_dsi_wait_idle(ctx, atomic);
	if (ret)
		return ret;

	writel(DSI_CMDQ_DCS_LONG_PKT, ctx->dsi0 + DSI_CMDQ_BASE + 0x0);
	writel(pkt1, ctx->dsi0 + DSI_CMDQ_BASE + 0x4);
	writel(pkt2, ctx->dsi0 + DSI_CMDQ_BASE + 0x8);
	writel(DSI_CMDQ_HS | 3U, ctx->dsi0 + DSI_CMDQ_SIZE);
	return mt6993_dsi_kick(ctx, atomic);
}

static void mt6993_ovl_arm_exdma(void __iomem *base)
{
	mt6993_rmw(base + OVL_EXDMA_SHADOW, 0, OVL_EXDMA_SHADOW_VAL);
	writel(0, base + OVL_EXDMA_CTRL);
	mt6993_rmw(base + OVL_EXDMA_FIFO, 0, OVL_EXDMA_FIFO_VAL);
	mt6993_rmw(base + OVL_EXDMA_MISC, 0, OVL_EXDMA_MISC_VAL);
	mt6993_rmw(base + OVL_EXDMA_EN, OVL_EXDMA_EN_CLR, OVL_EXDMA_EN_SET);
	mt6993_rmw(base + OVL_EXDMA_TRIG, 0, OVL_EXDMA_TRIG_COMMIT);
}

static int mt6993_simplefb_flush_frame(struct mt6993_simplefb_flush *ctx, bool atomic)
{
	unsigned int i;
	int ret;

	if (!mt6993_disp_hw_ready(ctx, atomic))
		return -ENODEV;

	/* Drain write-combined framebuffer writes to DRAM before OVL DMA reads. */
	wmb();

	ret = mt6993_dsi_send_window_cmd(ctx, MIPI_DCS_SET_COLUMN_ADDR,
					 0, ctx->width - 1, atomic);
	if (ret)
		return ret;

	ret = mt6993_dsi_send_window_cmd(ctx, MIPI_DCS_SET_PAGE_ADDR,
					 0, ctx->height - 1, atomic);
	if (ret)
		return ret;

	ret = mt6993_dsi_wait_idle(ctx, atomic);
	if (ret)
		return ret;

	writel(DSI_CMDQ_DCS_RAMWR_PKT, ctx->dsi0 + DSI_CMDQ_BASE);
	writel(DSI_CMDQ_HS | 1U, ctx->dsi0 + DSI_CMDQ_SIZE);

	for (i = 0; i < ctx->num_exdma; i++)
		mt6993_ovl_arm_exdma(ctx->exdma[i]);

	writel(0, ctx->dsi0 + DSI_INTEN);
	mt6993_rmw(ctx->dsi0 + DSI_CMD_CON, 0, DSI_CMD_CON_VAL);
	mt6993_rmw(ctx->dsi0 + DSI_PHY_LCCON, 0, BIT(0));

	wmb();
	for (i = 0; i < ARRAY_SIZE(ctx->mutex); i++)
		writel(1, ctx->mutex[i] + DISP_MUTEX0_EN);

	return mt6993_dsi_kick(ctx, atomic);
}

static void mt6993_simplefb_work(struct work_struct *work)
{
	struct delayed_work *dwork = to_delayed_work(work);
	struct mt6993_simplefb_flush *ctx =
		container_of(dwork, struct mt6993_simplefb_flush, dwork);
	unsigned int interval_ms = READ_ONCE(poll_ms);
	unsigned int burst = 0;
	int ret;

	if (interval_ms)
		atomic_set(&ctx->dirty, 1);

	while (burst < FLUSH_MAX_BURST && atomic_xchg(&ctx->dirty, 0)) {
		mutex_lock(&mt6993_fb_lock);
		if (rcu_access_pointer(g_mt6993_flush) == ctx)
			ret = mt6993_simplefb_flush_frame(ctx, false);
		else
			ret = -ENODEV;
		mutex_unlock(&mt6993_fb_lock);
		if (ret == -ETIMEDOUT)
			dev_warn_ratelimited(ctx->dev, "DSI busy timeout during frame flush\n");
		else if (ret)
			break;
		burst++;
	}

	if (atomic_read(&ctx->dirty))
		queue_delayed_work(ctx->wq, &ctx->dwork, 0);
	else if (interval_ms)
		queue_delayed_work(ctx->wq, &ctx->dwork, msecs_to_jiffies(interval_ms));
}

void mt6993_simplefb_lock(void)
{
	mutex_lock(&mt6993_fb_lock);
}

void mt6993_simplefb_unlock(void)
{
	mutex_unlock(&mt6993_fb_lock);
}

void mt6993_simplefb_flush_unlock(void)
{
	struct mt6993_simplefb_flush *ctx;

	ctx = rcu_dereference_protected(g_mt6993_flush,
					lockdep_is_held(&mt6993_fb_lock));
	if (ctx) {
		atomic_set(&ctx->dirty, 0);
		if (mt6993_simplefb_flush_frame(ctx, false) == -ETIMEDOUT) {
			/* Retry once after a frame. The worker never retries itself. */
			dev_warn_ratelimited(ctx->dev, "DSI busy timeout during frame flush\n");
			atomic_set(&ctx->dirty, 1);
			queue_delayed_work(ctx->wq, &ctx->dwork, msecs_to_jiffies(17));
		}
	}
	mutex_unlock(&mt6993_fb_lock);
}

void mt6993_simplefb_kick(void)
{
	struct mt6993_simplefb_flush *ctx;

	if (unlikely(oops_in_progress))
		return;

	rcu_read_lock();
	ctx = rcu_dereference(g_mt6993_flush);
	if (ctx) {
		atomic_set(&ctx->dirty, 1);
		queue_delayed_work(ctx->wq, &ctx->dwork, 0);
	}
	rcu_read_unlock();
}

void mt6993_simplefb_panic_flush(void)
{
	struct mt6993_simplefb_flush *ctx;

	rcu_read_lock();
	ctx = rcu_dereference(g_mt6993_flush);
	if (ctx && atomic_cmpxchg(&ctx->panicking, 0, 1) == 0) {
		mt6993_simplefb_flush_frame(ctx, true);
		atomic_set(&ctx->panicking, 0);
	}
	rcu_read_unlock();
}

static void __iomem *mt6993_map_region(struct platform_device *pdev,
				       const char *name, bool optional)
{
	struct resource *res;
	void __iomem *base;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);
	if (!res) {
		if (optional)
			return NULL;
		dev_err(&pdev->dev, "missing MEM resource %s\n", name);
		return IOMEM_ERR_PTR(-EINVAL);
	}

	base = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!base) {
		dev_err(&pdev->dev, "failed to map MEM resource %s\n", name);
		return IOMEM_ERR_PTR(-ENOMEM);
	}

	return base;
}

static int mt6993_simplefb_flush_probe(struct platform_device *pdev)
{
	static const char *const mutex_names[] = {
		"disp0_mutex0", "disp1_mutex0", "ovl0_mutex0",
	};
	struct device *dev = &pdev->dev;
	struct mt6993_simplefb_flush *ctx;
	void __iomem *exdma4;
	unsigned int i;

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->dev = dev;
	ctx->width = DEFAULT_PANEL_WIDTH;
	ctx->height = DEFAULT_PANEL_HEIGHT;
	device_property_read_u32(dev, "width", &ctx->width);
	device_property_read_u32(dev, "height", &ctx->height);
	if (!ctx->width || !ctx->height || ctx->width > U16_MAX || ctx->height > U16_MAX)
		return -EINVAL;

	ctx->scpsys = mt6993_map_region(pdev, "scpsys", false);
	if (IS_ERR(ctx->scpsys))
		return PTR_ERR(ctx->scpsys);

	ctx->mm_hwv = mt6993_map_region(pdev, "mm_hwv", false);
	if (IS_ERR(ctx->mm_hwv))
		return PTR_ERR(ctx->mm_hwv);

	ctx->dsi0 = mt6993_map_region(pdev, "dsi0", false);
	if (IS_ERR(ctx->dsi0))
		return PTR_ERR(ctx->dsi0);

	for (i = 0; i < ARRAY_SIZE(ctx->mutex); i++) {
		ctx->mutex[i] = mt6993_map_region(pdev, mutex_names[i], false);
		if (IS_ERR(ctx->mutex[i]))
			return PTR_ERR(ctx->mutex[i]);
	}

	ctx->exdma[0] = mt6993_map_region(pdev, "ovl_exdma3", false);
	if (IS_ERR(ctx->exdma[0]))
		return PTR_ERR(ctx->exdma[0]);
	ctx->num_exdma = 1;

	exdma4 = mt6993_map_region(pdev, "ovl_exdma4", true);
	if (IS_ERR(exdma4))
		return PTR_ERR(exdma4);
	if (exdma4)
		ctx->exdma[ctx->num_exdma++] = exdma4;

	if (!mt6993_disp_hw_ready(ctx, false)) {
		dev_info(dev, "LK display pipeline not active, skipping simplefb flush\n");
		return -ENODEV;
	}

	/*
	 * LK leaves a secondary overlay (exdma4) active on top of the main
	 * framebuffer (exdma3) for its unlocked-bootloader warning text.
	 * Clear that overlay buffer to transparent so it does not bleed over
	 * Linux/DRM output while keeping the OVL blender pipeline intact.
	 */
	if (ctx->num_exdma > 1) {
		u32 addr3 = readl(ctx->exdma[0] + OVL_EXDMA_ADDR);
		u32 addr4 = readl(ctx->exdma[1] + OVL_EXDMA_ADDR);
		u32 pitch4 = readl(ctx->exdma[1] + OVL_EXDMA_PITCH) & 0xffffU;
		u32 height4 = readl(ctx->exdma[1] + OVL_EXDMA_SRC_SIZE) >> 16;
		size_t sz4 = (size_t)pitch4 * height4;

		if (addr4 && addr4 != addr3 && sz4 && sz4 <= SZ_32M) {
			void __iomem *fb4 = ioremap_wc(addr4, sz4);

			if (fb4) {
				memset_io(fb4, 0, sz4);
				wmb();
				iounmap(fb4);
				dev_info(dev, "cleared LK overlay buffer 0x%08x (%zu bytes)\n",
					 addr4, sz4);
			}
		}
	}

	ctx->wq = alloc_ordered_workqueue("mt6993-fb-flush", WQ_HIGHPRI);
	if (!ctx->wq)
		return -ENOMEM;

	INIT_DELAYED_WORK(&ctx->dwork, mt6993_simplefb_work);
	platform_set_drvdata(pdev, ctx);

	rcu_assign_pointer(g_mt6993_flush, ctx);
	mt6993_simplefb_kick();

	dev_info(dev, "command-mode DSI flush active (%ux%u, %u exdma)\n",
		 ctx->width, ctx->height, ctx->num_exdma);
	return 0;
}

static void mt6993_simplefb_quiesce(struct mt6993_simplefb_flush *ctx)
{
	mutex_lock(&mt6993_fb_lock);
	rcu_assign_pointer(g_mt6993_flush, NULL);
	mutex_unlock(&mt6993_fb_lock);
	synchronize_rcu();
	cancel_delayed_work_sync(&ctx->dwork);
}

static void mt6993_simplefb_flush_remove(struct platform_device *pdev)
{
	struct mt6993_simplefb_flush *ctx = platform_get_drvdata(pdev);

	mt6993_simplefb_quiesce(ctx);
	destroy_workqueue(ctx->wq);
}

static void mt6993_simplefb_flush_shutdown(struct platform_device *pdev)
{
	mt6993_simplefb_quiesce(platform_get_drvdata(pdev));
}

static const struct of_device_id mt6993_simplefb_flush_of_match[] = {
	{ .compatible = "mediatek,mt6993-simplefb-flush" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6993_simplefb_flush_of_match);

static struct platform_driver mt6993_simplefb_flush_driver = {
	.probe = mt6993_simplefb_flush_probe,
	.remove = mt6993_simplefb_flush_remove,
	.shutdown = mt6993_simplefb_flush_shutdown,
	.driver = {
		.name = "mt6993-simplefb-flush",
		.of_match_table = mt6993_simplefb_flush_of_match,
	},
};
module_platform_driver(mt6993_simplefb_flush_driver);

MODULE_DESCRIPTION("MediaTek MT6993 simplefb command-mode DSI flush bridge");
MODULE_LICENSE("GPL");
