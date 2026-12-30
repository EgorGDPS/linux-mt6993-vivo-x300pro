// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native MT6993 DRM/KMS display driver (Phase 1: LK pipeline handoff)
 *
 * Drives the Vivo X300 Pro (PD2502) BOE NT37708 1260x2800 120 Hz command-mode
 * DSC OLED panel directly via zero-copy OVL_EXDMA3 hardware page-flipping,
 * DISP_MUTEX0 frame sync, and DSI0/MUTEX0 hardware interrupts.
 */

#include <linux/aperture.h>
#include <linux/backlight.h>
#include <linux/bits.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/property.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

#include <asm/virt.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_crtc.h>
#include <drm/drm_drv.h>
#include <drm/drm_encoder.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fbdev_dma.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_modes.h>
#include <drm/drm_modeset_helper.h>
#include <drm/drm_plane.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_vblank.h>

#define DRIVER_NAME			"mt6993-disp"
#define DRIVER_DESC			"MediaTek MT6993 Native Command-Mode DRM/KMS"

#define SCPSYS_MM_PROC_MTCMOS_STA	0x004c
#define SCPSYS_MM_PROC_ON_BIT		BIT(31)

#define MM_HWV_PD_CG_STA0		0x12900
#define MM_HWV_PD_CG_STA1		0x12904
#define MM_HWV_DISP_PD0_MASK		0xe3fc0000U
#define MM_HWV_DISP_PD1_MASK		BIT(13)

/* OVL EXDMA registers */
#define OVL_EXDMA_CTRL			0x004
#define OVL_EXDMA_TRIG			0x00c
#define OVL_EXDMA_TRIG_COMMIT		BIT(22)
#define OVL_EXDMA_EN			0x014
#define OVL_EXDMA_EN_SET		0x03000001U
#define OVL_EXDMA_EN_CLR		0x04000000U
#define OVL_EXDMA_SHADOW		0x020
#define OVL_EXDMA_SHADOW_VAL		0x00000011U
#define OVL_EXDMA_RST			0x024
#define OVL_EXDMA_SRC_SIZE		0x030
#define OVL_EXDMA_FIFO			0x1f4
#define OVL_EXDMA_FIFO_VAL		0xd0000000U
#define OVL_EXDMA_MISC			0x2a0
#define OVL_EXDMA_MISC_VAL		BIT(3)
#define OVL_EXDMA_PITCH_MSB		0x2f0
#define OVL_EXDMA_PITCH			0x2f4
#define OVL_EXDMA_ADDR			0xf40
#define OVL_EXDMA_ADDR_MSB		0xf4c

/* DISP_MUTEX0 registers */
#define DISP_MUTEX_INTEN		0x000
#define DISP_MUTEX_INTSTA		0x004
#define DISP_MUTEX_INT_EOF		BIT(8)
#define DISP_MUTEX0_EN			0x020

/* DSI0 registers */
#define DSI_START			0x000
#define DSI_INTEN			0x008
#define DSI_INTSTA			0x00c
#define DSI_INTSTA_CMD_DONE		BIT(1)
#define DSI_INTSTA_TE_RDY		BIT(2)
#define DSI_INTSTA_FRAME_DONE		BIT(4)
#define DSI_INTSTA_UNDERFLOW		BIT(12)
#define DSI_INTSTA_BUSY			BIT(31)
#define DSI_INTSTA_CLEAR_MASK		0x001dffdaU
#define DSI_CON_CTRL			0x030
#define DSI_CON_CTRL_RESET		BIT(0)
#define DSI_CMDQ_SIZE			0x044
#define DSI_CMDQ_HS			BIT(15)
#define DSI_CMD_CON			0x0d0
#define DSI_CMD_CON_VAL			0x00000006U
#define DSI_PHY_LCCON			0x1d0
#define DSI_MEM_CONTI			0x210
#define DSI_MEM_CONTI_VAL		0x00000918U
#define DSI_CMDQ_BASE			0x400

#define MIPI_DCS_ENTER_SLEEP_MODE	0x10
#define MIPI_DCS_EXIT_SLEEP_MODE	0x11
#define MIPI_DCS_SET_DISPLAY_OFF	0x28
#define MIPI_DCS_SET_DISPLAY_ON		0x29
#define MIPI_DCS_SET_COLUMN_ADDR	0x2a
#define MIPI_DCS_SET_PAGE_ADDR		0x2b
#define MIPI_DCS_SET_DISPLAY_BRIGHTNESS	0x51
#define DSI_CMDQ_DCS_SHORT_0_PKT(cmd)	(0x00000500U | ((u32)(cmd) << 16))
#define DSI_CMDQ_DCS_LONG_3_PKT		0x00033902U
#define DSI_CMDQ_DCS_LONG_PKT		0x00053902U
#define DSI_CMDQ_DCS_RAMWR_PKT		0x002c3909U

/*
 * Slider maximum. The panel goes up to 16383, but that is for short use in the sun
 * (hbm attribute): full drive all day heats and wears the OLED. 65% is fine to keep on.
 */
#define NT37708_MAX_BRIGHTNESS		10650
#define NT37708_HBM_BRIGHTNESS		16383
#define NT37708_DEFAULT_BRIGHTNESS	4095

#define DSI_WAIT_IDLE_US		50000

static bool use_irqs;
module_param(use_irqs, bool, 0644);
MODULE_PARM_DESC(use_irqs, "Wait on DSI0/MUTEX0 hardware IRQs (default: false, poll DSI_INTSTA_BUSY)");

static unsigned int min_frame_us = 9000;
module_param(min_frame_us, uint, 0644);
MODULE_PARM_DESC(min_frame_us, "Minimum frame period in us (default: 9000 = ~111 Hz, ensures >=800us idle gap)");

/*
 * The panel gives a pulse (TE) at the start of each of its own refreshes, every
 * 8.28 ms at 120 Hz, and a frame takes 8.0 ms to send. One started at the pulse
 * stays ahead of the line being shown all the way; one started at any other time
 * crosses it, which shows as green flashes and stray lines.
 */
#define TE_PERIOD_US			8282
#define TE_LATE_US			100	/* this long after the pulse is still in time */
#define TE_SPIN_US			250	/* awake this long before the pulse */
#define TE_TIMEOUT_US			20000

static bool use_te = true;
module_param(use_te, bool, 0644);
MODULE_PARM_DESC(use_te, "Start each frame at the panel's TE pulse (default: true)");

static unsigned long te_frames, te_missing;
module_param(te_frames, ulong, 0444);
MODULE_PARM_DESC(te_frames, "Frames started at a TE pulse");
module_param(te_missing, ulong, 0444);
MODULE_PARM_DESC(te_missing, "Frames sent without one, none came in 20 ms");

static bool force_lk_fb;
module_param(force_lk_fb, bool, 0644);
MODULE_PARM_DESC(force_lk_fb, "Copy GEM buffer into fixed LK FB 0xfd470000 instead of flipping OVL_EXDMA_ADDR");

static bool do_reset;
module_param(do_reset, bool, 0644);
MODULE_PARM_DESC(do_reset, "Pulse DSI_CON_CTRL reset on timeout (default: false)");

static bool enable_dpms = true;
module_param(enable_dpms, bool, 0644);
MODULE_PARM_DESC(enable_dpms, "Send NT37708 DCS 0x28/0x10 sleep and 0x11/0x29 wake on CRTC DPMS (default: true)");
#define DEFAULT_PANEL_WIDTH		1260
#define DEFAULT_PANEL_HEIGHT		2800
#define DEFAULT_PANEL_WIDTH_MM		70
#define DEFAULT_PANEL_HEIGHT_MM		156

/* Bootloader simplefb aperture handed off by LK */
#define LK_FB_BASE			0xfd470000ULL
#define LK_FB_SIZE			0x00dc0000ULL

struct mt6993_disp {
	struct drm_device drm;
	struct device *dev;

	void __iomem *dsi0;
	void __iomem *scpsys;
	void __iomem *mm_hwv;
	void __iomem *mutex[3];
	void __iomem *exdma[2];
	void __iomem *dsc0;
	void __iomem *lk_fb;
	unsigned int num_exdma;
	bool dumped_stall;

	int dsi_irq;
	int mutex_irq;

	u32 width;
	u32 height;
	u32 width_mm;
	u32 height_mm;

	struct drm_plane primary;
	struct drm_crtc crtc;
	struct drm_encoder encoder;
	struct drm_connector connector;

	struct workqueue_struct *wq;
	struct work_struct flip_work;
	struct completion frame_done;
	struct mutex hw_lock;
	struct backlight_device *backlight;

	spinlock_t lock;
	dma_addr_t pending_addr;
	void *pending_vaddr;
	u32 pending_pitch;
	u32 last_pitch;
	u32 active_vrefresh;
	u32 active_frame_us;
	u32 cur_brightness;
	u32 hw_brightness;
	bool hbm_enabled;
	struct drm_pending_vblank_event *pending_event;
	struct drm_pending_vblank_event *sending_event;
	ktime_t last_te;
	bool te_synced;
	bool flip_unsaid;
	bool flip_pending;
	bool panel_sleeping;
	bool hw_lost;

	unsigned long irq_dsi_count;
	unsigned long irq_mutex_count;
	unsigned long frame_count;
	unsigned long recovery_count;
};

static inline struct mt6993_disp *to_mt6993_disp(struct drm_device *drm)
{
	return container_of(drm, struct mt6993_disp, drm);
}

static inline void mt6993_rmw(void __iomem *reg, u32 clr, u32 set)
{
	u32 val = readl(reg);

	writel((val & ~clr) | set, reg);
}

static bool mt6993_disp_hw_ready(struct mt6993_disp *disp)
{
	u32 scp, pd0, pd1;

	scp = readl(disp->scpsys + SCPSYS_MM_PROC_MTCMOS_STA);
	if (!(scp & SCPSYS_MM_PROC_ON_BIT)) {
		if (!disp->hw_lost) {
			disp->hw_lost = true;
			dev_warn(disp->dev, "mm_proc off (0x%08x)\n", scp);
		}
		return false;
	}

	pd0 = readl(disp->mm_hwv + MM_HWV_PD_CG_STA0);
	pd1 = readl(disp->mm_hwv + MM_HWV_PD_CG_STA1);
	if ((pd0 & MM_HWV_DISP_PD0_MASK) != MM_HWV_DISP_PD0_MASK ||
	    (pd1 & MM_HWV_DISP_PD1_MASK) != MM_HWV_DISP_PD1_MASK) {
		if (!disp->hw_lost) {
			disp->hw_lost = true;
			dev_warn(disp->dev, "display PD off (pd0=0x%08x pd1=0x%08x)\n",
				 pd0, pd1);
		}
		return false;
	}

	disp->hw_lost = false;
	return true;
}

static int mt6993_dsi_wait_idle(struct mt6993_disp *disp)
{
	u32 status;

	return readl_poll_timeout(disp->dsi0 + DSI_INTSTA, status,
				  !(status & DSI_INTSTA_BUSY),
				  25, DSI_WAIT_IDLE_US);
}

static int mt6993_mutex_wait_idle(struct mt6993_disp *disp)
{
	unsigned int i;
	u32 val;
	int ret;

	for (i = 0; i < ARRAY_SIZE(disp->mutex); i++) {
		ret = readl_poll_timeout(disp->mutex[i] + DISP_MUTEX0_EN,
					 val, !(val & BIT(0)),
					 25, DSI_WAIT_IDLE_US);
		if (ret)
			return ret;
	}
	return 0;
}

static int mt6993_dsi_kick(struct mt6993_disp *disp, u32 done_mask)
{
	void __iomem *dsi0 = disp->dsi0;
	u32 val, status;

	mt6993_rmw(dsi0 + DSI_INTSTA, done_mask, 0);
	wmb();

	writel(DSI_MEM_CONTI_VAL, dsi0 + DSI_MEM_CONTI);
	val = readl(dsi0 + DSI_START);
	writel(val & ~BIT(0), dsi0 + DSI_START);
	writel(val | BIT(0), dsi0 + DSI_START);

	return readl_poll_timeout(dsi0 + DSI_INTSTA, status,
				  (status & done_mask) &&
				  !(status & DSI_INTSTA_BUSY),
				  25, DSI_WAIT_IDLE_US);
}

static int mt6993_dsi_send_window_cmd(struct mt6993_disp *disp,
				      u8 cmd, u16 start, u16 end)
{
	u32 pkt1 = cmd |
		   (((u32)(start >> 8) & 0xffU) << 8) |
		   (((u32)start & 0xffU) << 16) |
		   (((u32)(end >> 8) & 0xffU) << 24);
	u32 pkt2 = (u32)end & 0xffU;
	int ret;

	ret = mt6993_dsi_wait_idle(disp);
	if (ret)
		return ret;

	writel(DSI_CMDQ_DCS_LONG_PKT, disp->dsi0 + DSI_CMDQ_BASE + 0x0);
	writel(pkt1, disp->dsi0 + DSI_CMDQ_BASE + 0x4);
	writel(pkt2, disp->dsi0 + DSI_CMDQ_BASE + 0x8);
	writel(DSI_CMDQ_HS | 3U, disp->dsi0 + DSI_CMDQ_SIZE);

	return mt6993_dsi_kick(disp, DSI_INTSTA_CMD_DONE);
}

static int mt6993_dsi_send_dcs_short(struct mt6993_disp *disp, u8 cmd)
{
	int ret;

	ret = mt6993_dsi_wait_idle(disp);
	if (ret)
		return ret;

	writel(DSI_CMDQ_DCS_SHORT_0_PKT(cmd), disp->dsi0 + DSI_CMDQ_BASE);
	writel(DSI_CMDQ_HS | 1U, disp->dsi0 + DSI_CMDQ_SIZE);

	return mt6993_dsi_kick(disp, DSI_INTSTA_CMD_DONE);
}

static int mt6993_dsi_send_bl_raw_locked(struct mt6993_disp *disp, u32 level)
{
	u32 pkt1;
	int ret;

	if (!mt6993_disp_hw_ready(disp) || disp->panel_sleeping)
		return 0;

	if (level > NT37708_HBM_BRIGHTNESS)
		level = NT37708_HBM_BRIGHTNESS;

	ret = mt6993_dsi_wait_idle(disp);
	if (ret)
		return ret;

	pkt1 = MIPI_DCS_SET_DISPLAY_BRIGHTNESS |
	       (((level >> 8) & 0x3fU) << 8) |
	       ((level & 0xffU) << 16);

	writel(DSI_CMDQ_DCS_LONG_3_PKT, disp->dsi0 + DSI_CMDQ_BASE + 0x0);
	writel(pkt1, disp->dsi0 + DSI_CMDQ_BASE + 0x4);
	writel(DSI_CMDQ_HS | 2U, disp->dsi0 + DSI_CMDQ_SIZE);

	return mt6993_dsi_kick(disp, DSI_INTSTA_CMD_DONE);
}

static int mt6993_dsi_set_backlight_locked(struct mt6993_disp *disp, u32 level)
{
	u32 hw;

	if (level > NT37708_MAX_BRIGHTNESS)
		level = NT37708_MAX_BRIGHTNESS;

	disp->cur_brightness = level;
	hw = disp->hbm_enabled ?
		level * NT37708_HBM_BRIGHTNESS / NT37708_MAX_BRIGHTNESS : level;
	disp->hw_brightness = hw;
	return mt6993_dsi_send_bl_raw_locked(disp, hw);
}

static ssize_t hbm_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mt6993_disp *disp = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", disp->hbm_enabled ? 1U : 0U);
}

static ssize_t hbm_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct mt6993_disp *disp = dev_get_drvdata(dev);
	struct backlight_device *bd;
	bool enable, prev;
	int ret = 0;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;

	mutex_lock(&disp->hw_lock);
	prev = disp->hbm_enabled;
	disp->hbm_enabled = enable;
	bd = disp->backlight;
	if (!prev && enable) {
		/* Keep panel brightness unchanged; the slider now covers 0..16383 */
		disp->cur_brightness = disp->hw_brightness * NT37708_MAX_BRIGHTNESS /
				       NT37708_HBM_BRIGHTNESS;
	} else if (prev && !enable) {
		if (disp->hw_brightness > NT37708_MAX_BRIGHTNESS) {
			disp->hw_brightness = NT37708_MAX_BRIGHTNESS;
			ret = mt6993_dsi_send_bl_raw_locked(disp, disp->hw_brightness);
		}
		disp->cur_brightness = disp->hw_brightness;
	}
	if (bd)
		bd->props.brightness = disp->cur_brightness;
	mutex_unlock(&disp->hw_lock);

	if (ret)
		return ret;
	if (bd)
		kobject_uevent(&bd->dev.kobj, KOBJ_CHANGE);
	dev_info(disp->dev, "Sun Mode (HBM) %s (slider=%u/%u, hw=%u)\n",
		 enable ? "unlocked" : "capped",
		 disp->cur_brightness, NT37708_MAX_BRIGHTNESS,
		 disp->hw_brightness);
	return count;
}
static DEVICE_ATTR_RW(hbm);

static int mt6993_backlight_update_status(struct backlight_device *bd)
{
	struct mt6993_disp *disp = bl_get_data(bd);
	u32 level = backlight_get_brightness(bd);
	int ret;

	mutex_lock(&disp->hw_lock);
	ret = mt6993_dsi_set_backlight_locked(disp, level);
	mutex_unlock(&disp->hw_lock);
	return ret;
}

static int mt6993_backlight_get_brightness(struct backlight_device *bd)
{
	struct mt6993_disp *disp = bl_get_data(bd);

	return disp->cur_brightness;
}

static const struct backlight_ops mt6993_backlight_ops = {
	.update_status = mt6993_backlight_update_status,
	.get_brightness = mt6993_backlight_get_brightness,
};

static void mt6993_ovl_arm_exdma(void __iomem *base)
{
	mt6993_rmw(base + OVL_EXDMA_SHADOW, 0, OVL_EXDMA_SHADOW_VAL);
	writel(0, base + OVL_EXDMA_CTRL);
	mt6993_rmw(base + OVL_EXDMA_FIFO, 0, OVL_EXDMA_FIFO_VAL);
	mt6993_rmw(base + OVL_EXDMA_MISC, 0, OVL_EXDMA_MISC_VAL);
	mt6993_rmw(base + OVL_EXDMA_EN, OVL_EXDMA_EN_CLR, OVL_EXDMA_EN_SET);
	mt6993_rmw(base + OVL_EXDMA_TRIG, 0, OVL_EXDMA_TRIG_COMMIT);
}

static irqreturn_t mt6993_dsi0_irq(int irq, void *dev_id)
{
	struct mt6993_disp *disp = dev_id;
	u32 status = readl(disp->dsi0 + DSI_INTSTA);
	u32 clear = status & (DSI_INTSTA_CMD_DONE | DSI_INTSTA_FRAME_DONE);

	if (!clear)
		return IRQ_NONE;

	mt6993_rmw(disp->dsi0 + DSI_INTSTA, clear, 0);
	disp->irq_dsi_count++;

	if ((clear & (DSI_INTSTA_FRAME_DONE | DSI_INTSTA_CMD_DONE)) &&
	    !(readl(disp->dsi0 + DSI_INTSTA) & DSI_INTSTA_BUSY))
		complete(&disp->frame_done);

	return IRQ_HANDLED;
}

static irqreturn_t mt6993_mutex0_irq(int irq, void *dev_id)
{
	struct mt6993_disp *disp = dev_id;
	u32 status = readl(disp->mutex[0] + DISP_MUTEX_INTSTA);

	if (!status)
		return IRQ_NONE;

	writel(0, disp->mutex[0] + DISP_MUTEX_INTSTA);
	disp->irq_mutex_count++;

	if ((status & DISP_MUTEX_INT_EOF) &&
	    !(readl(disp->dsi0 + DSI_INTSTA) & DSI_INTSTA_BUSY))
		complete(&disp->frame_done);

	return IRQ_HANDLED;
}

static void mt6993_dump_regs(struct mt6993_disp *disp, const char *tag)
{
	dev_info(disp->dev,
		 "DUMP[%s] DSI: start=%08x inten=%08x intsta=%08x r10=%08x r14=%08x r18=%08x r1c=%08x con=%08x r34=%08x cmdq=%08x te=%08x cmdcon=%08x\n",
		 tag,
		 readl(disp->dsi0 + 0x000), readl(disp->dsi0 + 0x008),
		 readl(disp->dsi0 + 0x00c), readl(disp->dsi0 + 0x010),
		 readl(disp->dsi0 + 0x014), readl(disp->dsi0 + 0x018),
		 readl(disp->dsi0 + 0x01c), readl(disp->dsi0 + 0x030),
		 readl(disp->dsi0 + 0x034), readl(disp->dsi0 + 0x044),
		 readl(disp->dsi0 + 0x060), readl(disp->dsi0 + 0x0d0));
	dev_info(disp->dev,
		 "DUMP[%s] DSI_DBG: 180=%08x 184=%08x 188=%08x 18c=%08x 190=%08x 194=%08x 198=%08x 19c=%08x lccon=%08x memc=%08x mutex=[%x,%x,%x]\n",
		 tag,
		 readl(disp->dsi0 + 0x180), readl(disp->dsi0 + 0x184),
		 readl(disp->dsi0 + 0x188), readl(disp->dsi0 + 0x18c),
		 readl(disp->dsi0 + 0x190), readl(disp->dsi0 + 0x194),
		 readl(disp->dsi0 + 0x198), readl(disp->dsi0 + 0x19c),
		 readl(disp->dsi0 + 0x1d0), readl(disp->dsi0 + 0x210),
		 readl(disp->mutex[0] + DISP_MUTEX0_EN),
		 readl(disp->mutex[1] + DISP_MUTEX0_EN),
		 readl(disp->mutex[2] + DISP_MUTEX0_EN));
	dev_info(disp->dev,
		 "DUMP[%s] OVL3: ctrl=%08x en=%08x shd=%08x sz=%08x fifo=%08x pmsb=%08x pitch=%08x addr=%08x_%08x\n",
		 tag,
		 readl(disp->exdma[0] + OVL_EXDMA_CTRL),
		 readl(disp->exdma[0] + OVL_EXDMA_EN),
		 readl(disp->exdma[0] + OVL_EXDMA_SHADOW),
		 readl(disp->exdma[0] + OVL_EXDMA_SRC_SIZE),
		 readl(disp->exdma[0] + OVL_EXDMA_FIFO),
		 readl(disp->exdma[0] + OVL_EXDMA_PITCH_MSB),
		 readl(disp->exdma[0] + OVL_EXDMA_PITCH),
		 readl(disp->exdma[0] + OVL_EXDMA_ADDR_MSB),
		 readl(disp->exdma[0] + OVL_EXDMA_ADDR));
	dev_info(disp->dev,
		 "DUMP[%s] OVL3_GS: 108=%08x 110=%08x 1e0=%08x 1f8=%08x 1fc=%08x 20c=%08x DSI_BUF: 300=%08x 304=%08x 314=%08x 318=%08x 324=%08x 328=%08x\n",
		 tag,
		 readl(disp->exdma[0] + 0x108), readl(disp->exdma[0] + 0x110),
		 readl(disp->exdma[0] + 0x1e0), readl(disp->exdma[0] + 0x1f8),
		 readl(disp->exdma[0] + 0x1fc), readl(disp->exdma[0] + 0x20c),
		 readl(disp->dsi0 + 0x300), readl(disp->dsi0 + 0x304),
		 readl(disp->dsi0 + 0x314), readl(disp->dsi0 + 0x318),
		 readl(disp->dsi0 + 0x324), readl(disp->dsi0 + 0x328));
	if (disp->dsc0)
		dev_info(disp->dev,
			 "DUMP[%s] DSC0: 00=%08x 04=%08x 08=%08x 0c=%08x 10=%08x 18=%08x 1c=%08x 20=%08x 24=%08x\n",
			 tag,
			 readl(disp->dsc0 + 0x00), readl(disp->dsc0 + 0x04),
			 readl(disp->dsc0 + 0x08), readl(disp->dsc0 + 0x0c),
			 readl(disp->dsc0 + 0x10), readl(disp->dsc0 + 0x18),
			 readl(disp->dsc0 + 0x1c), readl(disp->dsc0 + 0x20),
			 readl(disp->dsc0 + 0x24));
}

static int mt6993_dsi_recover(struct mt6993_disp *disp, const char *reason,
			      dma_addr_t addr, u32 pitch)
{
	u32 intsta_before = readl(disp->dsi0 + DSI_INTSTA);
	u32 con = readl(disp->dsi0 + DSI_CON_CTRL);
	u32 m0 = readl(disp->mutex[0] + DISP_MUTEX0_EN);
	u32 m1 = readl(disp->mutex[1] + DISP_MUTEX0_EN);
	u32 m2 = readl(disp->mutex[2] + DISP_MUTEX0_EN);
	unsigned int i;
	int ret;

	disp->recovery_count++;

	for (i = 0; i < ARRAY_SIZE(disp->mutex); i++) {
		writel(0, disp->mutex[i] + DISP_MUTEX0_EN);
		writel(0, disp->mutex[i] + DISP_MUTEX_INTSTA);
	}
	wmb();

	writel(0, disp->dsi0 + DSI_START);
	writel(con | DSI_CON_CTRL_RESET, disp->dsi0 + DSI_CON_CTRL);
	udelay(20);
	writel(con & ~DSI_CON_CTRL_RESET, disp->dsi0 + DSI_CON_CTRL);
	udelay(20);
	mt6993_rmw(disp->dsi0 + DSI_INTSTA, DSI_INTSTA_CLEAR_MASK, 0);
	wmb();

	ret = mt6993_dsi_wait_idle(disp);
	dev_warn_ratelimited(disp->dev,
			     "DSI0 recovery #%lu (%s) frame=%lu dma=%pad pitch=%u mutex=[%x,%x,%x]->[%x,%x,%x] intsta=0x%08x->0x%08x idle=%d\n",
			     disp->recovery_count, reason, disp->frame_count,
			     &addr, pitch, m0, m1, m2,
			     readl(disp->mutex[0] + DISP_MUTEX0_EN),
			     readl(disp->mutex[1] + DISP_MUTEX0_EN),
			     readl(disp->mutex[2] + DISP_MUTEX0_EN),
			     intsta_before, readl(disp->dsi0 + DSI_INTSTA), ret);
	return ret;
}

/* The new buffer is the one being read from here on: tell DRM, once per frame. */
static void mt6993_disp_flip_done(struct mt6993_disp *disp)
{
	struct drm_pending_vblank_event *event = disp->sending_event;
	unsigned long flags;

	if (!disp->flip_unsaid)
		return;
	disp->flip_unsaid = false;
	disp->sending_event = NULL;
	drm_crtc_handle_vblank(&disp->crtc);
	if (event) {
		spin_lock_irqsave(&disp->drm.event_lock, flags);
		drm_crtc_send_vblank_event(&disp->crtc, event);
		spin_unlock_irqrestore(&disp->drm.event_lock, flags);
	}
}

/* Until the panel's next pulse, or no time at all if it has only just been. */
static void mt6993_disp_wait_te(struct mt6993_disp *disp)
{
	void __iomem *intsta = disp->dsi0 + DSI_INTSTA;
	s64 since = ktime_us_delta(ktime_get(), disp->last_te);
	u32 status, left;
	int ret = -ETIMEDOUT;

	disp->te_synced = false;
	if (!use_te)
		return;

	/* The flag was cleared at the last pulse used, so it now stands for a later one. */
	if (since < TE_PERIOD_US + TE_LATE_US && (readl(intsta) & DSI_INTSTA_TE_RDY)) {
		disp->last_te = ktime_add_us(disp->last_te, TE_PERIOD_US);
		goto synced;
	}

	/* Flags are cleared by writing 0. */
	writel((u32)~DSI_INTSTA_TE_RDY, intsta);
	if (since < USEC_PER_SEC) {
		left = TE_PERIOD_US - (u32)since % TE_PERIOD_US;
		if (left > TE_SPIN_US + 50) {
			usleep_range(left - TE_SPIN_US - 50, left - TE_SPIN_US);
			writel((u32)~DSI_INTSTA_TE_RDY, intsta);
		}
		ret = readl_poll_timeout_atomic(intsta, status, status & DSI_INTSTA_TE_RDY,
						2, 2 * TE_SPIN_US);
	}
	if (ret)
		ret = readl_poll_timeout(intsta, status, status & DSI_INTSTA_TE_RDY,
					 10, TE_TIMEOUT_US);
	if (ret) {
		te_missing++;
		return;
	}
	disp->last_te = ktime_get();
synced:
	te_frames++;
	disp->te_synced = true;
}

static int mt6993_disp_send_frame_once(struct mt6993_disp *disp,
				       dma_addr_t addr, void *vaddr, u32 pitch,
				       const char **fail_stage)
{
	unsigned int i;
	int ret;

	/* Exact mt6993_simplefb_flush_frame() register sequence. */
	wmb();

	ret = mt6993_dsi_send_window_cmd(disp, MIPI_DCS_SET_COLUMN_ADDR,
					 0, disp->width - 1);
	if (ret) {
		*fail_stage = "caset";
		return ret;
	}

	ret = mt6993_dsi_send_window_cmd(disp, MIPI_DCS_SET_PAGE_ADDR,
					 0, disp->height - 1);
	if (ret) {
		*fail_stage = "paset";
		return ret;
	}

	ret = mt6993_dsi_wait_idle(disp);
	if (ret) {
		*fail_stage = "pre-dsi";
		return ret;
	}

	ret = mt6993_mutex_wait_idle(disp);
	if (ret) {
		*fail_stage = "pre-mutex";
		return ret;
	}

	writel(DSI_CMDQ_DCS_RAMWR_PKT, disp->dsi0 + DSI_CMDQ_BASE);
	writel(DSI_CMDQ_HS | 1U, disp->dsi0 + DSI_CMDQ_SIZE);

	if (force_lk_fb && disp->lk_fb && vaddr) {
		u32 row_bytes = min(pitch, 5120U);
		u32 y;

		for (y = 0; y < disp->height; y++)
			memcpy_toio(disp->lk_fb + (size_t)y * 5120U,
				    (const u8 *)vaddr + (size_t)y * pitch,
				    row_bytes);
		wmb();
	} else {
		/* Program zero-copy scanout buffer address & pitch into OVL_EXDMA3. */
		writel(lower_32_bits(addr), disp->exdma[0] + OVL_EXDMA_ADDR);
		mt6993_rmw(disp->exdma[0] + OVL_EXDMA_ADDR_MSB, 0x0fU,
			   upper_32_bits(addr) & 0x0fU);
		mt6993_rmw(disp->exdma[0] + OVL_EXDMA_PITCH, 0xffffU, pitch & 0xffffU);
	}

	if (disp->frame_count == 0)
		dev_info(disp->dev, "first frame: dma=%pad pitch=%u\n",
			 &addr, pitch);

	for (i = 0; i < disp->num_exdma; i++)
		mt6993_ovl_arm_exdma(disp->exdma[i]);

	writel(0, disp->dsi0 + DSI_INTEN);
	mt6993_rmw(disp->dsi0 + DSI_CMD_CON, 0, DSI_CMD_CON_VAL);
	mt6993_rmw(disp->dsi0 + DSI_PHY_LCCON, 0, BIT(0));

	/*
	 * Arm DISP_MUTEX0_EN and kick DSI_START atomically with IRQs disabled
	 * so preemption/IRQs cannot split OVL_EXDMA3/DSC0 start from DSI0 start.
	 */
	mt6993_disp_wait_te(disp);
	{
		unsigned long irq_flags;
		u32 val, status;

		local_irq_save(irq_flags);
		if (disp->te_synced)
			writel((u32)~DSI_INTSTA_TE_RDY, disp->dsi0 + DSI_INTSTA);
		mt6993_rmw(disp->dsi0 + DSI_INTSTA,
			   DSI_INTSTA_CMD_DONE | DSI_INTSTA_FRAME_DONE, 0);
		writel(DSI_MEM_CONTI_VAL, disp->dsi0 + DSI_MEM_CONTI);
		wmb();

		for (i = 0; i < ARRAY_SIZE(disp->mutex); i++)
			writel(1, disp->mutex[i] + DISP_MUTEX0_EN);
		wmb();

		val = readl(disp->dsi0 + DSI_START);
		writel(val & ~BIT(0), disp->dsi0 + DSI_START);
		writel(val | BIT(0), disp->dsi0 + DSI_START);
		local_irq_restore(irq_flags);
		mt6993_disp_flip_done(disp);

		ret = readl_poll_timeout(disp->dsi0 + DSI_INTSTA, status,
					 (status & DSI_INTSTA_CMD_DONE) &&
					 !(status & DSI_INTSTA_BUSY),
					 25, DSI_WAIT_IDLE_US);
	}
	if (ret) {
		*fail_stage = "ramwr-kick";
		return ret;
	}

	ret = mt6993_mutex_wait_idle(disp);
	if (ret)
		*fail_stage = "post-mutex";
	return ret;
}

static int mt6993_disp_send_frame(struct mt6993_disp *disp, dma_addr_t addr,
				  void *vaddr, u32 pitch)
{
	unsigned int attempt;
	ktime_t t0;
	s64 elapsed_us;
	u32 intsta;
	u32 pace_us;
	int ret = 0;

	mutex_lock(&disp->hw_lock);

	if (!mt6993_disp_hw_ready(disp) || disp->panel_sleeping) {
		mutex_unlock(&disp->hw_lock);
		return -ENODEV;
	}

	t0 = ktime_get();

	if (pitch != disp->last_pitch) {
		dev_info(disp->dev, "frame %lu: pitch %u -> %u (dma=%pad force_lk_fb=%d)\n",
			 disp->frame_count, disp->last_pitch, pitch, &addr, force_lk_fb);
		disp->last_pitch = pitch;
	}

	for (attempt = 0; attempt < 2; attempt++) {
		const char *stage = "ok";

		ret = mt6993_disp_send_frame_once(disp, addr, vaddr, pitch, &stage);
		intsta = readl(disp->dsi0 + DSI_INTSTA);
		if (!ret) {
			if (intsta & DSI_INTSTA_UNDERFLOW) {
				mt6993_rmw(disp->dsi0 + DSI_INTSTA,
					   DSI_INTSTA_UNDERFLOW, 0);
				dev_warn_ratelimited(disp->dev,
						     "DSI0 sticky underflow cleared on frame %lu (intsta=0x%08x)\n",
						     disp->frame_count, intsta);
			}
			break;
		}

		if (ret == -ETIMEDOUT) {
			if (!disp->dumped_stall) {
				disp->dumped_stall = true;
				dev_warn(disp->dev,
					 "FIRST STALL stage=%s frame=%lu dma=%pad pitch=%u\n",
					 stage, disp->frame_count, &addr, pitch);
				mt6993_dump_regs(disp, "stall");
			}
			if (do_reset) {
				mt6993_dsi_recover(disp,
						   (intsta & DSI_INTSTA_UNDERFLOW) ?
						   "underflow-timeout" : stage,
						   addr, pitch);
				if (attempt == 0)
					continue;
			}
		}
		mutex_unlock(&disp->hw_lock);
		return ret;
	}

	elapsed_us = ktime_us_delta(ktime_get(), t0);
	if (disp->frame_count < 3)
		dev_info(disp->dev, "frame %lu done in %lld us (intsta=0x%08x)\n",
			 disp->frame_count, elapsed_us,
			 readl(disp->dsi0 + DSI_INTSTA));

	disp->frame_count++;
	pace_us = disp->active_frame_us ? disp->active_frame_us : min_frame_us;
	mutex_unlock(&disp->hw_lock);

	/* The pulses set the pace; at 60 Hz the one in between is let go by. */
	if (disp->te_synced) {
		pace_us = pace_us > TE_PERIOD_US * 3 / 2 ? TE_PERIOD_US * 3 / 2 : 0;
		elapsed_us = ktime_us_delta(ktime_get(), disp->last_te);
	}

	if (pace_us && elapsed_us < pace_us) {
		unsigned long pad = pace_us - elapsed_us;

		if (pad > 20000)
			pad = 20000;
		usleep_range(pad, pad + 200);
	}

	return 0;
}

static void mt6993_draw_boot_el_badge(struct mt6993_disp *disp, void *vaddr, u32 pitch)
{
	/* 5x7 crisp bitmap glyphs for 'E', 'L', '1', '2' (bit 4 = leftmost pixel) */
	static const u8 glyph_E[7] = { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f };
	static const u8 glyph_L[7] = { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f };
	static const u8 glyph_1[7] = { 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e };
	static const u8 glyph_2[7] = { 0x0e, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1f };
	const u8 *glyphs[3];
	const bool is_el2 = is_hyp_mode_available();
	/* XBGR8888 (0x00BBGGRR): bright emerald for EL2, bright amber for EL1 */
	const u32 fg = is_el2 ? 0x0088ff00U : 0x0000aaffU;
	const u32 bg = 0x001c140eU;
	const u32 scale = 36;
	const u32 char_w = 5 * scale;   /* 180 px */
	const u32 char_h = 7 * scale;   /* 252 px */
	const u32 gap = 48;
	const u32 total_w = 3 * char_w + 2 * gap; /* 636 px */
	const u32 pad_x = 64, pad_y = 56, border = 10;
	const u32 box_w = total_w + 2 * pad_x;    /* 764 px */
	const u32 box_h = char_h + 2 * pad_y;     /* 364 px */
	const u32 stride_px = pitch / 4;
	u32 *fb = vaddr;
	u32 bx0, by0, gx0, gy0;
	u32 y, x, c, row, col, sy, sx;

	if (!fb || pitch < disp->width * 4 || disp->width < box_w || disp->height < box_h)
		return;

	glyphs[0] = glyph_E;
	glyphs[1] = glyph_L;
	glyphs[2] = is_el2 ? glyph_2 : glyph_1;

	bx0 = (disp->width - box_w) / 2;
	by0 = (disp->height - box_h) / 2;

	/* Draw dark background card with colored border */
	for (y = 0; y < box_h; y++) {
		u32 *line = fb + (by0 + y) * stride_px + bx0;
		bool y_edge = (y < border || y >= box_h - border);

		for (x = 0; x < box_w; x++) {
			bool is_border = y_edge || x < border || x >= box_w - border;

			line[x] = is_border ? fg : bg;
		}
	}

	/* Draw big "EL2" or "EL1" glyphs */
	gx0 = bx0 + pad_x;
	gy0 = by0 + pad_y;
	for (c = 0; c < 3; c++) {
		u32 cx = gx0 + c * (char_w + gap);

		for (row = 0; row < 7; row++) {
			u8 bits = glyphs[c][row];

			for (col = 0; col < 5; col++) {
				if (!(bits & BIT(4 - col)))
					continue;
				for (sy = 0; sy < scale; sy++) {
					u32 *line = fb + (gy0 + row * scale + sy) * stride_px +
						    cx + col * scale;

					for (sx = 0; sx < scale; sx++)
						line[sx] = fg;
				}
			}
		}
	}
	wmb();
}

static void mt6993_disp_flip_work(struct work_struct *work)
{
	struct mt6993_disp *disp = container_of(work, struct mt6993_disp, flip_work);
	struct drm_pending_vblank_event *event;
	unsigned long flags;
	dma_addr_t addr;
	void *vaddr;
	u32 pitch;
	int ret;

	for (;;) {
		spin_lock_irqsave(&disp->lock, flags);
		if (!disp->flip_pending) {
			spin_unlock_irqrestore(&disp->lock, flags);
			break;
		}
		addr = disp->pending_addr;
		vaddr = disp->pending_vaddr;
		pitch = disp->pending_pitch;
		event = disp->pending_event;
		disp->pending_event = NULL;
		disp->flip_pending = false;
		disp->sending_event = event;
		disp->flip_unsaid = true;
		spin_unlock_irqrestore(&disp->lock, flags);

		if (addr && pitch) {
			ret = mt6993_disp_send_frame(disp, addr, vaddr, pitch);
	if (ret == -ETIMEDOUT)
		dev_warn_ratelimited(disp->dev,
				     "DSI timeout on frame %lu (dma=%pad pitch=%u intsta=0x%08x)\n",
				     disp->frame_count, &addr, pitch,
				     readl(disp->dsi0 + DSI_INTSTA));
		}

		/* nothing was sent, or not as far as its start */
		mt6993_disp_flip_done(disp);
	}
}

/* Primary Plane */
static const u32 mt6993_plane_formats[] = {
	DRM_FORMAT_XBGR8888,
	DRM_FORMAT_XRGB8888,
};

static const u64 mt6993_plane_modifiers[] = {
	DRM_FORMAT_MOD_LINEAR,
	DRM_FORMAT_MOD_INVALID,
};

static int mt6993_plane_atomic_check(struct drm_plane *plane,
				     struct drm_atomic_commit *state)
{
	struct mt6993_disp *disp = to_mt6993_disp(plane->dev);
	struct drm_plane_state *new_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state;

	if (!new_state->crtc || !new_state->fb)
		return 0;

	crtc_state = drm_atomic_get_new_crtc_state(state, new_state->crtc);
	if (!crtc_state)
		return -EINVAL;

	if (!IS_ALIGNED(new_state->fb->pitches[0], 16))
		return -EINVAL;

	if (new_state->src_w >> 16 != disp->width ||
	    new_state->src_h >> 16 != disp->height)
		return -EINVAL;

	return drm_atomic_helper_check_plane_state(new_state, crtc_state,
						   DRM_PLANE_NO_SCALING,
						   DRM_PLANE_NO_SCALING,
						   false, true);
}

static void mt6993_plane_atomic_update(struct drm_plane *plane,
				       struct drm_atomic_commit *state)
{
	/* Scanout latch happens in crtc_atomic_flush so event & DMA addr stay atomic. */
}

static const struct drm_plane_helper_funcs mt6993_plane_helper_funcs = {
	.prepare_fb = drm_gem_plane_helper_prepare_fb,
	.atomic_check = mt6993_plane_atomic_check,
	.atomic_update = mt6993_plane_atomic_update,
};

static const struct drm_plane_funcs mt6993_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.atomic_create_state = drm_atomic_helper_plane_create_state,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static void mt6993_update_refresh_pace(struct mt6993_disp *disp,
				       const struct drm_display_mode *mode)
{
	u32 vrefresh = mode ? drm_mode_vrefresh(mode) : 120;
	u32 pace_us;

	if (!vrefresh)
		vrefresh = 120;
	pace_us = (vrefresh <= 65) ? 16666U : min_frame_us;

	if (vrefresh != disp->active_vrefresh || pace_us != disp->active_frame_us) {
		disp->active_vrefresh = vrefresh;
		disp->active_frame_us = pace_us;
		dev_info(disp->dev, "refresh rate set to %u Hz (pace=%u us)\n",
			 vrefresh, pace_us);
	}
}

/* CRTC */
static void mt6993_crtc_atomic_enable(struct drm_crtc *crtc,
				      struct drm_atomic_commit *state)
{
	struct mt6993_disp *disp = to_mt6993_disp(crtc->dev);

	mt6993_update_refresh_pace(disp, &crtc->state->adjusted_mode);

	mutex_lock(&disp->hw_lock);
	if (enable_dpms && disp->panel_sleeping && mt6993_disp_hw_ready(disp)) {
		dev_info(disp->dev, "OLED wake (0x11 -> 0x29, bl=%u)\n",
			 disp->cur_brightness);
		mt6993_dsi_send_dcs_short(disp, MIPI_DCS_EXIT_SLEEP_MODE);
		msleep(120);
		mt6993_dsi_send_dcs_short(disp, MIPI_DCS_SET_DISPLAY_ON);
		msleep(20);
		disp->panel_sleeping = false;
		mt6993_dsi_send_bl_raw_locked(disp, disp->hw_brightness);
	}
	mutex_unlock(&disp->hw_lock);

	dev_info(disp->dev, "crtc_atomic_enable (frame=%lu, %u Hz)\n",
		 disp->frame_count, disp->active_vrefresh);
	drm_crtc_vblank_on(crtc);
}

static void mt6993_crtc_atomic_disable(struct drm_crtc *crtc,
				       struct drm_atomic_commit *state)
{
	struct mt6993_disp *disp = to_mt6993_disp(crtc->dev);

	dev_info(disp->dev, "crtc_atomic_disable (frame=%lu)\n", disp->frame_count);
	drm_crtc_vblank_off(crtc);
	flush_work(&disp->flip_work);

	mutex_lock(&disp->hw_lock);
	if (enable_dpms && !disp->panel_sleeping && mt6993_disp_hw_ready(disp)) {
		dev_info(disp->dev, "OLED sleep (0x28 -> 0x10)\n");
		mt6993_dsi_send_dcs_short(disp, MIPI_DCS_SET_DISPLAY_OFF);
		msleep(20);
		mt6993_dsi_send_dcs_short(disp, MIPI_DCS_ENTER_SLEEP_MODE);
		msleep(100);
		disp->panel_sleeping = true;
	}
	mutex_unlock(&disp->hw_lock);
}

static void mt6993_crtc_atomic_flush(struct drm_crtc *crtc,
				     struct drm_atomic_commit *state)
{
	struct mt6993_disp *disp = to_mt6993_disp(crtc->dev);
	struct drm_plane_state *pstate = disp->primary.state;
	struct drm_pending_vblank_event *event = crtc->state->event;
	dma_addr_t addr = 0;
	void *vaddr = NULL;
	u32 pitch = 0;
	unsigned long flags;

	crtc->state->event = NULL;
	mt6993_update_refresh_pace(disp, &crtc->state->adjusted_mode);

	if (pstate && pstate->fb && pstate->visible) {
		struct drm_gem_dma_object *obj = drm_fb_dma_get_gem_obj(pstate->fb, 0);

		addr = drm_fb_dma_get_gem_addr(pstate->fb, pstate, 0);
		vaddr = obj ? obj->vaddr : NULL;
		pitch = pstate->fb->pitches[0];
	}

	if (!addr && !event)
		return;

	spin_lock_irqsave(&disp->lock, flags);
	if (disp->pending_event) {
		/* Deliver any superseded event immediately to avoid stalling userspace. */
		unsigned long eflags;

		spin_lock_irqsave(&disp->drm.event_lock, eflags);
		drm_crtc_send_vblank_event(crtc, disp->pending_event);
		spin_unlock_irqrestore(&disp->drm.event_lock, eflags);
	}
	disp->pending_addr = addr;
	disp->pending_vaddr = vaddr;
	disp->pending_pitch = pitch;
	disp->pending_event = event;
	disp->flip_pending = true;
	spin_unlock_irqrestore(&disp->lock, flags);

	queue_work(disp->wq, &disp->flip_work);
}

static const struct drm_crtc_helper_funcs mt6993_crtc_helper_funcs = {
	.atomic_enable = mt6993_crtc_atomic_enable,
	.atomic_disable = mt6993_crtc_atomic_disable,
	.atomic_flush = mt6993_crtc_atomic_flush,
};

static const struct drm_crtc_funcs mt6993_crtc_funcs = {
	.destroy = drm_crtc_cleanup,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_create_state = drm_atomic_helper_crtc_create_state,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
};

/* Encoder & Connector */
static const struct drm_encoder_funcs mt6993_encoder_funcs = {
	.destroy = drm_encoder_cleanup,
};

/* BOE NT37708 exact timings from vendor cpd2453-panel-boe-nt37708-cmd.ko */
static const struct drm_display_mode mt6993_mode_120hz = {
	.clock = 438084,
	.hdisplay = 1260,
	.hsync_start = 1270,
	.hsync_end = 1280,
	.htotal = 1290,
	.vdisplay = 2800,
	.vsync_start = 2810,
	.vsync_end = 2820,
	.vtotal = 2830,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static const struct drm_display_mode mt6993_mode_60hz = {
	.clock = 219042,
	.hdisplay = 1260,
	.hsync_start = 1270,
	.hsync_end = 1280,
	.htotal = 1290,
	.vdisplay = 2800,
	.vsync_start = 2810,
	.vsync_end = 2820,
	.vtotal = 2830,
	.type = DRM_MODE_TYPE_DRIVER,
};

static int mt6993_connector_get_modes(struct drm_connector *connector)
{
	struct mt6993_disp *disp = to_mt6993_disp(connector->dev);
	struct drm_display_mode *m120, *m60;
	int count = 0;

	m120 = drm_mode_duplicate(connector->dev, &mt6993_mode_120hz);
	if (m120) {
		m120->width_mm = disp->width_mm;
		m120->height_mm = disp->height_mm;
		drm_mode_set_name(m120);
		drm_mode_probed_add(connector, m120);
		count++;
	}

	m60 = drm_mode_duplicate(connector->dev, &mt6993_mode_60hz);
	if (m60) {
		m60->width_mm = disp->width_mm;
		m60->height_mm = disp->height_mm;
		drm_mode_set_name(m60);
		drm_mode_probed_add(connector, m60);
		count++;
	}

	connector->display_info.width_mm = disp->width_mm;
	connector->display_info.height_mm = disp->height_mm;
	return count;
}

static const struct drm_connector_helper_funcs mt6993_connector_helper_funcs = {
	.get_modes = mt6993_connector_get_modes,
};

static const struct drm_connector_funcs mt6993_connector_funcs = {
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.atomic_create_state = drm_atomic_helper_connector_create_state,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static const struct drm_mode_config_funcs mt6993_mode_config_funcs = {
	.fb_create = drm_gem_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static int mt6993_dumb_create(struct drm_file *file_priv,
			      struct drm_device *drm,
			      struct drm_mode_create_dumb *args)
{
	/* Align stride to 256 bytes to match LK OVL_EXDMA3 pitch (5120 for 1260x32bpp). */
	args->pitch = ALIGN(args->width * DIV_ROUND_UP(args->bpp, 8), 256);
	args->size = args->pitch * args->height;
	return drm_gem_dma_dumb_create_internal(file_priv, drm, args);
}

DEFINE_DRM_GEM_DMA_FOPS(mt6993_drm_fops);

static const struct drm_driver mt6993_drm_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC,
	.fops = &mt6993_drm_fops,
	DRM_GEM_DMA_DRIVER_OPS_WITH_DUMB_CREATE(mt6993_dumb_create),
	DRM_FBDEV_DMA_DRIVER_OPS,
	.name = DRIVER_NAME,
	.desc = DRIVER_DESC,
	.major = 1,
	.minor = 0,
};

static void __iomem *mt6993_map_idx(struct platform_device *pdev,
				    unsigned int idx, bool optional)
{
	struct resource *res;
	void __iomem *base;

	res = platform_get_resource(pdev, IORESOURCE_MEM, idx);
	if (!res) {
		if (optional)
			return NULL;
		dev_err(&pdev->dev, "missing MEM resource index %u\n", idx);
		return IOMEM_ERR_PTR(-EINVAL);
	}

	base = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!base)
		return IOMEM_ERR_PTR(-ENOMEM);
	return base;
}

static int mt6993_disp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6993_disp *disp;
	struct drm_device *drm;
	void __iomem *exdma4;
	int ret;

	/* MT6993 OVL_EXDMA3 supports 36-bit physical addresses (ADDR + ADDR_MSB), avoiding swiotlb on 16 GiB RAM. */
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(36));
	if (ret)
		return ret;

	disp = devm_drm_dev_alloc(dev, &mt6993_drm_driver,
				  struct mt6993_disp, drm);
	if (IS_ERR(disp))
		return PTR_ERR(disp);

	drm = &disp->drm;
	disp->dev = dev;
	spin_lock_init(&disp->lock);
	mutex_init(&disp->hw_lock);
	init_completion(&disp->frame_done);
	INIT_WORK(&disp->flip_work, mt6993_disp_flip_work);
	disp->cur_brightness = NT37708_DEFAULT_BRIGHTNESS;
	disp->hw_brightness = NT37708_DEFAULT_BRIGHTNESS;
	disp->active_vrefresh = 120;
	disp->active_frame_us = min_frame_us;

	disp->width = DEFAULT_PANEL_WIDTH;
	disp->height = DEFAULT_PANEL_HEIGHT;
	disp->width_mm = DEFAULT_PANEL_WIDTH_MM;
	disp->height_mm = DEFAULT_PANEL_HEIGHT_MM;
	device_property_read_u32(dev, "width", &disp->width);
	device_property_read_u32(dev, "height", &disp->height);
	device_property_read_u32(dev, "width-mm", &disp->width_mm);
	device_property_read_u32(dev, "height-mm", &disp->height_mm);

	/* Map fixed resource indices: 0=dsi0, 1=scpsys, 2=mm_hwv, 3..5=mutex, 6..7=exdma */
	disp->dsi0 = mt6993_map_idx(pdev, 0, false);
	if (IS_ERR(disp->dsi0))
		return PTR_ERR(disp->dsi0);
	disp->scpsys = mt6993_map_idx(pdev, 1, false);
	if (IS_ERR(disp->scpsys))
		return PTR_ERR(disp->scpsys);
	disp->mm_hwv = mt6993_map_idx(pdev, 2, false);
	if (IS_ERR(disp->mm_hwv))
		return PTR_ERR(disp->mm_hwv);
	disp->mutex[0] = mt6993_map_idx(pdev, 3, false);
	if (IS_ERR(disp->mutex[0]))
		return PTR_ERR(disp->mutex[0]);
	disp->mutex[1] = mt6993_map_idx(pdev, 4, false);
	if (IS_ERR(disp->mutex[1]))
		return PTR_ERR(disp->mutex[1]);
	disp->mutex[2] = mt6993_map_idx(pdev, 5, false);
	if (IS_ERR(disp->mutex[2]))
		return PTR_ERR(disp->mutex[2]);
	disp->exdma[0] = mt6993_map_idx(pdev, 6, false);
	if (IS_ERR(disp->exdma[0]))
		return PTR_ERR(disp->exdma[0]);
	disp->num_exdma = 1;

	exdma4 = mt6993_map_idx(pdev, 7, true);
	if (IS_ERR(exdma4))
		return PTR_ERR(exdma4);
	if (exdma4)
		disp->exdma[disp->num_exdma++] = exdma4;

	if (!mt6993_disp_hw_ready(disp)) {
		dev_info(dev, "LK display pipeline not active, skipping mt6993-disp\n");
		return -ENODEV;
	}

	disp->dsc0 = devm_ioremap(dev, 0x3e7f0000, 0x1000);

	dev_info(dev, "LK OVL_EXDMA3: addr=0x%08x_%08x pitch=0x%08x pitch_msb=0x%08x fifo=0x%08x size=0x%08x en=0x%08x dsi_intsta=0x%08x\n",
		 readl(disp->exdma[0] + OVL_EXDMA_ADDR_MSB),
		 readl(disp->exdma[0] + OVL_EXDMA_ADDR),
		 readl(disp->exdma[0] + OVL_EXDMA_PITCH),
		 readl(disp->exdma[0] + OVL_EXDMA_PITCH_MSB),
		 readl(disp->exdma[0] + OVL_EXDMA_FIFO),
		 readl(disp->exdma[0] + OVL_EXDMA_SRC_SIZE),
		 readl(disp->exdma[0] + OVL_EXDMA_EN),
		 readl(disp->dsi0 + DSI_INTSTA));
	dev_info(dev, "STATE: mutex_en=[%08x,%08x,%08x] dsi_dbg=[%08x,%08x,%08x,%08x] ovl_ctrl=%08x\n",
		 readl(disp->mutex[0] + DISP_MUTEX0_EN),
		 readl(disp->mutex[1] + DISP_MUTEX0_EN),
		 readl(disp->mutex[2] + DISP_MUTEX0_EN),
		 readl(disp->dsi0 + 0x160),
		 readl(disp->dsi0 + 0x164),
		 readl(disp->dsi0 + 0x168),
		 readl(disp->dsi0 + 0x16c),
		 readl(disp->exdma[0] + OVL_EXDMA_CTRL));

	if (readl(disp->dsi0 + DSI_INTSTA) & (DSI_INTSTA_BUSY | DSI_INTSTA_UNDERFLOW))
		mt6993_dsi_recover(disp, "probe-busy", 0, 0);

	/* Clear LK unlocked-bootloader warning overlay (OVL_EXDMA4) to transparent. */
	if (disp->num_exdma > 1) {
		u32 addr3 = readl(disp->exdma[0] + OVL_EXDMA_ADDR);
		u32 addr4 = readl(disp->exdma[1] + OVL_EXDMA_ADDR);
		u32 pitch4 = readl(disp->exdma[1] + OVL_EXDMA_PITCH) & 0xffffU;
		u32 height4 = readl(disp->exdma[1] + OVL_EXDMA_SRC_SIZE) >> 16;
		size_t sz4 = (size_t)pitch4 * height4;

		if (addr4 && addr4 != addr3 && sz4 && sz4 <= SZ_32M) {
			void __iomem *fb4 = ioremap_wc(addr4, sz4);

			if (fb4) {
				memset_io(fb4, 0, sz4);
				wmb();
				iounmap(fb4);
			}
		}
	}

	/* Take over cleanly from simpledrm now that hardware is confirmed active. */
	ret = aperture_remove_conflicting_devices(LK_FB_BASE, LK_FB_SIZE, DRIVER_NAME);
	if (ret)
		return ret;

	disp->lk_fb = devm_ioremap_wc(dev, LK_FB_BASE, LK_FB_SIZE);
	if (disp->lk_fb) {
		memset_io(disp->lk_fb, 0, LK_FB_SIZE);
		mt6993_draw_boot_el_badge(disp, (void __force *)disp->lk_fb, 5120U);
		mt6993_disp_send_frame(disp, LK_FB_BASE, NULL, 5120U);
		msleep(1000);
	}

	/* Request optional hardware IRQs (SPI 453 DSI0, SPI 454 MUTEX0). */
	writel(0, disp->dsi0 + DSI_INTEN);
	writel(0, disp->mutex[0] + DISP_MUTEX_INTEN);

	disp->dsi_irq = platform_get_irq_optional(pdev, 0);
	if (disp->dsi_irq > 0) {
		ret = devm_request_irq(dev, disp->dsi_irq, mt6993_dsi0_irq,
				       0, "mt6993-dsi0", disp);
		if (ret) {
			dev_warn(dev, "failed to request dsi0 irq %d: %d\n",
				 disp->dsi_irq, ret);
			disp->dsi_irq = -1;
		}
	}

	disp->mutex_irq = platform_get_irq_optional(pdev, 1);
	if (disp->mutex_irq > 0) {
		ret = devm_request_irq(dev, disp->mutex_irq, mt6993_mutex0_irq,
				       0, "mt6993-mutex0", disp);
		if (ret) {
			dev_warn(dev, "failed to request mutex0 irq %d: %d\n",
				 disp->mutex_irq, ret);
			disp->mutex_irq = -1;
		}
	}

	disp->wq = alloc_ordered_workqueue("mt6993-disp", WQ_HIGHPRI);
	if (!disp->wq)
		return -ENOMEM;

	ret = drmm_mode_config_init(drm);
	if (ret)
		goto err_wq;

	drm->mode_config.min_width = 64;
	drm->mode_config.max_width = 4096;
	drm->mode_config.min_height = 64;
	drm->mode_config.max_height = 4096;
	drm->mode_config.preferred_depth = 32;
	drm->mode_config.funcs = &mt6993_mode_config_funcs;

	ret = drm_universal_plane_init(drm, &disp->primary, 0,
				       &mt6993_plane_funcs,
				       mt6993_plane_formats,
				       ARRAY_SIZE(mt6993_plane_formats),
				       mt6993_plane_modifiers,
				       DRM_PLANE_TYPE_PRIMARY, NULL);
	if (ret)
		goto err_wq;
	drm_plane_helper_add(&disp->primary, &mt6993_plane_helper_funcs);

	ret = drm_crtc_init_with_planes(drm, &disp->crtc, &disp->primary,
					NULL, &mt6993_crtc_funcs, NULL);
	if (ret)
		goto err_wq;
	drm_crtc_helper_add(&disp->crtc, &mt6993_crtc_helper_funcs);

	disp->encoder.possible_crtcs = drm_crtc_mask(&disp->crtc);
	ret = drm_encoder_init(drm, &disp->encoder, &mt6993_encoder_funcs,
			       DRM_MODE_ENCODER_DSI, NULL);
	if (ret)
		goto err_wq;

	ret = drm_connector_init(drm, &disp->connector, &mt6993_connector_funcs,
				 DRM_MODE_CONNECTOR_DSI);
	if (ret)
		goto err_wq;
	drm_connector_helper_add(&disp->connector, &mt6993_connector_helper_funcs);

	ret = drm_connector_attach_encoder(&disp->connector, &disp->encoder);
	if (ret)
		goto err_wq;

	ret = drm_vblank_init(drm, 1);
	if (ret)
		goto err_wq;

	drm_mode_config_reset(drm);
	platform_set_drvdata(pdev, disp);

	ret = drm_dev_register(drm, 0);
	if (ret)
		goto err_wq;

	drm_client_setup_with_fourcc(drm, DRM_FORMAT_XBGR8888);

	{
		struct backlight_properties bl_props = {
			.type = BACKLIGHT_RAW,
			.max_brightness = NT37708_MAX_BRIGHTNESS,
			/* desktops would add a log curve and go nearly black */
			.scale = BACKLIGHT_SCALE_NON_LINEAR,
			.brightness = disp->cur_brightness,
		};

		disp->backlight = devm_backlight_device_register(dev, DRIVER_NAME, dev,
								 disp, &mt6993_backlight_ops,
								 &bl_props);
		if (IS_ERR(disp->backlight)) {
			dev_warn(dev, "failed to register backlight: %ld\n",
				 PTR_ERR(disp->backlight));
			disp->backlight = NULL;
		}
	}

	if (device_create_file(dev, &dev_attr_hbm))
		dev_warn(dev, "failed to create hbm sysfs attribute\n");

	dev_info(dev, "native KMS active (%ux%u@120Hz, dsi_irq=%d mutex_irq=%d, bl=%s)\n",
		 disp->width, disp->height, disp->dsi_irq, disp->mutex_irq,
		 disp->backlight ? "yes" : "no");
	return 0;

err_wq:
	destroy_workqueue(disp->wq);
	return ret;
}

static void mt6993_disp_remove(struct platform_device *pdev)
{
	struct mt6993_disp *disp = platform_get_drvdata(pdev);

	device_remove_file(&pdev->dev, &dev_attr_hbm);
	drm_dev_unregister(&disp->drm);
	drm_atomic_helper_shutdown(&disp->drm);
	flush_work(&disp->flip_work);
	destroy_workqueue(disp->wq);
}

static void mt6993_disp_shutdown(struct platform_device *pdev)
{
	struct mt6993_disp *disp = platform_get_drvdata(pdev);

	drm_atomic_helper_shutdown(&disp->drm);
}

/* The panel keeps showing its last picture on its own, so turn it off for sleep. */
static int mt6993_disp_suspend(struct device *dev)
{
	struct mt6993_disp *disp = dev_get_drvdata(dev);

	return drm_mode_config_helper_suspend(&disp->drm);
}

static int mt6993_disp_resume(struct device *dev)
{
	struct mt6993_disp *disp = dev_get_drvdata(dev);

	return drm_mode_config_helper_resume(&disp->drm);
}

static DEFINE_SIMPLE_DEV_PM_OPS(mt6993_disp_pm_ops, mt6993_disp_suspend,
				mt6993_disp_resume);

static const struct of_device_id mt6993_disp_of_match[] = {
	{ .compatible = "mediatek,mt6993-simplefb-flush" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6993_disp_of_match);

static struct platform_driver mt6993_disp_driver = {
	.probe = mt6993_disp_probe,
	.remove = mt6993_disp_remove,
	.shutdown = mt6993_disp_shutdown,
	.driver = {
		.name = DRIVER_NAME,
		.of_match_table = mt6993_disp_of_match,
		.pm = pm_sleep_ptr(&mt6993_disp_pm_ops),
	},
};
module_platform_driver(mt6993_disp_driver);

MODULE_DESCRIPTION(DRIVER_DESC);
MODULE_LICENSE("GPL");
