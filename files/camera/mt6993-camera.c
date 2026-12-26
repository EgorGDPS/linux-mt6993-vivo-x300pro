// SPDX-License-Identifier: GPL-2.0
/*
 * MediaTek MT6993 camera capture: MIPI CSI-2 ports (4-lane D-PHY) into memory.
 *
 *   sensor -> CSI port n -> async stage n -> output stage 0 -> CAMSV A -> memory
 *
 * Every port with a camera is a sub-device; the enabled media link selects the one that is
 * captured. Only one camera can run at a time.
 *
 * No image processing is used: frames are stored as the sensor sends them, one 16-bit word
 * per pixel. Power domains and clocks are switched through the multimedia voter, which works
 * without firmware but only in the strictly nested order of cam_power[].
 *
 * Receiver set-up follows MediaTek's GPL-2.0 mtk_cam-seninf-hw_phy_3_0.c.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <media/media-device.h>
#include <media/v4l2-async.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mc.h>
#include <media/v4l2-subdev.h>
#include <media/videobuf2-dma-contig.h>
#include <media/videobuf2-v4l2.h>

#include "mt6993-camera-regs.h"

#define CAM_MIN_WIDTH		64
#define CAM_MIN_HEIGHT		64
#define CAM_MAX_WIDTH		4096
#define CAM_MAX_HEIGHT		3072
#define CAM_DEF_WIDTH		4080
#define CAM_DEF_HEIGHT		3072
#define CSI_DT_RAW10		0x2b
#define CSI_PORTS		6
#define CSI_PORT_SIZE		0x8000
/* Data lane settle time in receiver clocks (130 MHz). 9 to 15 work with the S5KJN1, 20 does not. */
#define CSI_SETTLE		12
/* The same for a C-PHY trio: 70 ns, less the 6 clocks the receiver adds */
#define CSI_SETTLE_CPHY		13
#define CSI_HEADER_CPHY		4	/* for three trios */

/* Set a field of a register; the names come from mt6993-camera-regs.h */
#define CAM_FIELD(base, reg, field, val) do {					\
	void __iomem *__p = (base) + (reg);					\
	writel((readl(__p) & ~field##_MASK) |					\
	       (((u32)(val) << field##_SHIFT) & field##_MASK), __p);		\
} while (0)

/* CAMSV */
#define SV_DMA_EN		0x040
#define SV_DCM_DIS		0x07c
#define SV_SEN_MODE		0x140
#define  SV_SEN_CMOS_EN		BIT(0)
#define  SV_SEN_16_PIXELS	BIT(4)		/* per clock; 8 are too slow for the C-PHY sensors */
#define  SV_SEN_FLUSH		BIT(11)
#define  SV_SEN_SUB_EN		BIT(13)
#define SV_VF_CON		0x148
#define SV_DDR_CFG		0x150
#define SV_BW_QOS_CFG		0x158
#define  SV_REQUEST_ON		(BIT(4) | BIT(1))
#define SV_DB_CTL		0x1b4
#define  SV_DB_EN		BIT(30)
#define SV_GROUP_TAG0		0x1b8
#define SV_LAST_TAG		0x1c8
#define SV_FIRST_TAG		0x1cc
#define SV_SW_CTL		0x1d0
#define SV_DONE_EN		0x344
#define SV_DONE			0x348
#define  SV_DONE_TAG0		BIT(0)
#define SV_ERR_EN		0x34c
#define SV_ERR			0x350
#define  SV_ERR_SRAM_FULL	BIT(0)
#define  SV_ERR_GRAB		BIT(8)
#define  SV_ERR_OVERRUN		BIT(9)
#define  SV_ERR_DB_LOAD		BIT(10)
#define SV_SOF_EN		0x35c
#define SV_SOF			0x360
#define  SV_SOF_TAG0		BIT(2)
#define SV_CHANNEL_EN		0x36c
#define SV_CHANNEL		0x370
#define SV_FBC0			0x540
#define  SV_FBC0_RCNT_INC	BIT(7)
#define  SV_FBC0_EN		(BIT(16) | BIT(15))
#define SV_FBC1			0x544
#define SV_GRAB_PXL		0x548
#define SV_GRAB_LIN		0x54c
#define SV_FORMAT		0x554
#define  SV_FORMAT_RAW10	1
#define  SV_FORMAT_UNPACK	BIT(6)
#define SV_DMA_CON(n)		(0x1000 + (n) * 4)
#define SV_DMA_RESET		0x1020
#define SV_DMA_ADDR		0x1200
#define SV_DMA_ADDR_HI		0x1204
#define SV_DMA_BASIC		0x1210
#define SV_INNER		0x8000		/* values in use for the current frame */

/* Output stage */
#define OMUX_PATH_CFG		0x008
#define  OMUX_PATH_16_PIXELS	BIT(0)
#define OMUX_SOURCE_0		0x00c
#define OMUX_SOURCE_1		0x010
#define OMUX_SRC_SEL		0x018
#define OMUX_CFG_DONE		0x01c
#define OMUX_CFG_CTRL		0x020
#define OMUX_CFG_RDY		0x02c
#define OMUX_IRQ_EN		0x040
#define OMUX_FILTER_0		0x100
#define OMUX_SIZE_0		0x104
#define OMUX_FORMAT_0		0x114
#define  OMUX_FORMAT_RAW10	1

/* Receiver top */
#define SENINF_ASYNC_CG		0x0008
#define SENINF_OMUX_CG		0x000c
#define ASYNC_CFG		0x1000
#define ASYNC_SPLIT		0x100c
#define CAM_MAIN_AFIFO_SPLIT	0x07dc

/* Multimedia voter: vote set, clear at +4, own votes at +8 */
#define VOTER_IDLE		0x10000

struct cam_vote {
	u32 set, busy, ack, mask;
	const char *name;
};

#define VOTE_MUX(m, n)		{ 0x20600, 0x12030, 0, m, n }
#define VOTE_PD0(b, n)		{ 0x20700, 0x1131c, 0x12900, BIT(b), n }
#define VOTE_PD1(b, n)		{ 0x2070c, 0x11334, 0x12904, BIT(b), n }
#define VOTE_CG(g, m, n)	{ 0x20000 + (g) * 0xc, 0x11800 + (g) * 4, 0, m, n }

/* A domain powers down only while the clocks of its parent run, hence the nesting. */
static const struct cam_vote cam_power[] = {
	VOTE_MUX(0, "clock sources"),		/* the mask depends on the port */
	VOTE_PD0(16, "cam_vcore"),
	VOTE_CG(35, ~0U, "cam_vcore clocks"),
	VOTE_PD0(15, "cam_main"),
	VOTE_CG(22, 0x2060e3, "cam_main clocks"),
	VOTE_PD0(8, "cam_mraw"),
	VOTE_CG(34, 0x87066, "cam_mraw clocks"),
	VOTE_PD1(11, "csi_bs_rx"),
};

struct cam_buffer {
	struct vb2_v4l2_buffer vb;
	struct list_head list;
};

struct mt6993_cam;

struct cam_csi {
	struct mt6993_cam *cam;
	u32 port;
	bool cphy;		/* three C-PHY trios instead of four D-PHY lanes */
	struct v4l2_subdev sd;
	struct media_pad pads[2];
	struct v4l2_subdev *sensor;
	u32 sensor_pad;
	bool registered;
};

struct cam_async {
	struct v4l2_async_connection asc;
	struct cam_csi *csi;
};

struct mt6993_cam {
	struct device *dev;
	void __iomem *sv, *seninf, *omux, *csi_base, *cam_main, *voter, *cksys;
	int irq[2];		/* frame end and errors; frame start */
	bool stuck;		/* the voter did not finish; nothing works until a restart */

	struct media_device mdev;
	struct v4l2_device v4l2_dev;
	struct v4l2_async_notifier notifier;

	struct cam_csi *csis[CSI_PORTS];
	struct cam_csi *csi;		/* the one in use, set before power on */

	struct video_device vdev;
	struct media_pad vdev_pad;
	struct vb2_queue queue;
	struct mutex lock;		/* video node and queue */
	struct v4l2_pix_format pix;

	spinlock_t buf_lock;		/* fields below, against the interrupt */
	struct list_head pending;
	struct cam_buffer *next;	/* address written, used from the next frame start */
	struct cam_buffer *active;	/* being filled */
	u32 sequence;
	bool frame_error;
	u32 errors, error_bits, dropped;
};

struct cam_format {
	u32 code, fourcc;
};

static const struct cam_format cam_formats[] = {
	{ MEDIA_BUS_FMT_SGRBG10_1X10, V4L2_PIX_FMT_SGRBG10 },
	{ MEDIA_BUS_FMT_SRGGB10_1X10, V4L2_PIX_FMT_SRGGB10 },
	{ MEDIA_BUS_FMT_SBGGR10_1X10, V4L2_PIX_FMT_SBGGR10 },
	{ MEDIA_BUS_FMT_SGBRG10_1X10, V4L2_PIX_FMT_SGBRG10 },
};

static const struct cam_format *cam_format_by_code(u32 code)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(cam_formats); i++)
		if (cam_formats[i].code == code)
			return &cam_formats[i];
	return NULL;
}

static const struct cam_format *cam_format_by_fourcc(u32 fourcc)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(cam_formats); i++)
		if (cam_formats[i].fourcc == fourcc)
			return &cam_formats[i];
	return NULL;
}

/* Power and clocks */

static int cam_vote(struct mt6993_cam *cam, const struct cam_vote *vote, bool on)
{
	u32 mask = vote->mask, val;
	int ret;

	if (cam->stuck)
		return -EIO;
	if (!mask) {	/* cam, camtm, receiver, receiver port */
		mask = BIT(2) | BIT(3) | BIT(17) | BIT(17 + cam->csi->port);
	}

	ret = readl_poll_timeout(cam->voter + VOTER_IDLE, val, (val & 0xffff) <= 1, 1, 2000);
	if (ret)
		goto err;
	writel(mask, cam->voter + vote->set + (on ? 0 : 4));
	ret = readl_poll_timeout(cam->voter + vote->set + 8, val,
				 (val & mask) == (on ? mask : 0), 1, 2000);
	usleep_range(100, 200);
	if (!ret)
		ret = readl_poll_timeout(cam->voter + vote->busy, val, !(val & mask), 1, 20000);
	if (!ret && vote->ack)
		ret = readl_poll_timeout(cam->voter + vote->ack, val,
					 (val & mask) == (on ? mask : 0), 10, 20000);
	if (!ret)
		return 0;
err:
	cam->stuck = true;
	dev_err(cam->dev, "%s did not switch %s, cameras need a restart\n", vote->name,
		on ? "on" : "off");
	return ret;
}

static void cam_clock_source(struct mt6993_cam *cam, u32 cfg, int shift, u32 mask, u32 sel, int upd)
{
	writel(mask << shift, cam->cksys + cfg + 8);
	writel(sel << shift, cam->cksys + cfg + 4);
	writel(BIT(upd), cam->cksys + 4);
}

static void cam_power_off(struct mt6993_cam *cam)
{
	int i;

	for (i = ARRAY_SIZE(cam_power) - 1; i >= 0; i--)
		cam_vote(cam, &cam_power[i], false);
}

/*
 * Not runtime PM: that also resumes the device while it is being registered, when no port
 * is selected, and nothing here needs power unless a camera runs.
 */
static int cam_power_on(struct mt6993_cam *cam)
{
	u32 port = cam->csi->port;
	bool fast = cam->csi->cphy;
	u32 speed = fast ? 7 : 4;
	int i, ret;

	/*
	 * From the always-on oscillator, no PLL needed: 130 MHz, or 260 MHz with C-PHY. The
	 * main camera sends 2.5 pixels per ns, too much for 16 pixels per clock at 130 MHz.
	 */
	cam_clock_source(cam, 0x40, 8, 0xf, fast ? 4 : 2, 13);	/* cam */
	cam_clock_source(cam, 0x40, 16, 0x7, 2, 14);	/* camtm */
	cam_clock_source(cam, 0x50, 8, 0xf, speed, 17);	/* receiver */
	if (port)					/* receiver port */
		cam_clock_source(cam, 0x50 + (port + 1) / 4 * 0x10, (port + 1) % 4 * 8, 0xf, speed,
				 17 + port);

	for (i = 0; i < ARRAY_SIZE(cam_power); i++) {
		ret = cam_vote(cam, &cam_power[i], true);
		if (ret)
			return ret;
	}
	return 0;
}

/* CSI-2 receiver */

static void __iomem *csi_regs(struct cam_csi *csi)
{
	return csi->cam->csi_base + csi->port * CSI_PORT_SIZE;
}

#define CSI_ANA_A(csi)		(csi_regs(csi))
#define CSI_ANA_B(csi)		(csi_regs(csi) + 0x1000)
#define CSI_DPHY(csi)		(csi_regs(csi) + 0x2000)
#define CSI_CPHY(csi)		(csi_regs(csi) + 0x3000)
#define CSI_MAC_TOP(csi)		(csi_regs(csi) + 0x4000)
#define CSI_MAC(csi)		(csi_regs(csi) + 0x5000)

#define A(reg, field, val)	CAM_FIELD(b, reg, field, val)

static void csi_ana_init(void __iomem *b)
{
	A(CDPHY_RX_ANA_1, RG_CSI0_BG_LPRX_VTL_SEL, 4);
	A(CDPHY_RX_ANA_1, RG_CSI0_BG_LPRX_VTH_SEL, 4);
	A(CDPHY_RX_ANA_2, RG_CSI0_BG_ALP_RX_VTL_SEL, 4);
	A(CDPHY_RX_ANA_2, RG_CSI0_BG_ALP_RX_VTH_SEL, 4);
	A(CDPHY_RX_ANA_1, RG_CSI0_BG_VREF_SEL, 4);
	A(CDPHY_RX_ANA_3, RG_CSI0_EQ_DES_VREF_SEL, 0x10);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_BW, 1);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_IS, 1);
	A(CDPHY_RX_ANA_14, RG_CSI0_CDPHY_EQ_OS_IS, 1);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_DG0_EN, 0);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_DG1_EN, 0);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_SR0, 0);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_SR1, 0);
	A(CDPHY_RX_ANA_2, RG_CSI0_L0P_T0A_HSRT_CODE, 0x10);
	A(CDPHY_RX_ANA_2, RG_CSI0_L0N_T0B_HSRT_CODE, 0x10);
	A(CDPHY_RX_ANA_3, RG_CSI0_L1P_T0C_HSRT_CODE, 0x10);
	A(CDPHY_RX_ANA_3, RG_CSI0_L1N_T1A_HSRT_CODE, 0x10);
	A(CDPHY_RX_ANA_4, RG_CSI0_L2P_T1B_HSRT_CODE, 0x10);
	A(CDPHY_RX_ANA_4, RG_CSI0_L2N_T1C_HSRT_CODE, 0x10);
	A(CDPHY_RX_ANA_8, RG_CSI0_RESERVE, 0x400);
}

static void csi_ana_setup(void __iomem *b, bool clock)
{
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_EN, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_DPHY_L0_CKMODE_EN, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_DPHY_L1_CKMODE_EN, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_DPHY_L2_CKMODE_EN, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_DPHY_L0_CKSEL, 1);
	A(CDPHY_RX_ANA_0, RG_CSI0_DPHY_L1_CKSEL, 1);
	A(CDPHY_RX_ANA_0, RG_CSI0_DPHY_L2_CKSEL, 1);
	if (clock)
		A(CDPHY_RX_ANA_0, RG_CSI0_DPHY_L2_CKMODE_EN, 1);
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_HSMODE_EN, 1);
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_HSMODE_EN, 1);
	A(CDPHY_RX_ANA_14, RG_CSI0_LDO_X26M_EN, 0);
	A(CDPHY_RX_ANA_14, RG_CSI0_LDO_LP_EN, 1);
	A(CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_16BIT_EN, 1);
	A(CDPHY_RX_ASYM_AFIFO_CTRL_0, L1_AFIFO_16BIT_EN, 1);
	A(CDPHY_RX_ASYM_AFIFO_CTRL_0, L2_AFIFO_16BIT_EN, 1);
	A(CDPHY_RX_ANA_3, RG_CSI0_CDPHY_16BIT_SEL, 1);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_IS, 1);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_BW, 0);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_IS_RDC, 0);
	A(CDPHY_RX_ANA_14, RG_CSI0_CDPHY_EQ_OS_IS, 0);
}

/* For 2.5 to 4.5 Gsym/s per trio */
static void csi_ana_setup_cphy(void __iomem *b)
{
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_CDR_FIRST_EDGE_EN, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_CDR_FIRST_EDGE_EN, 0);
	A(CDPHY_RX_ANA_2, RG_CSI0_CPHY_T0_CDR_SELF_CAL_EN, 0);
	A(CDPHY_RX_ANA_2, RG_CSI0_CPHY_T1_CDR_SELF_CAL_EN, 0);
	A(CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_16BIT_EN, 1);
	A(CDPHY_RX_ASYM_AFIFO_CTRL_0, L1_AFIFO_16BIT_EN, 1);
	A(CDPHY_RX_ASYM_AFIFO_CTRL_0, L2_AFIFO_16BIT_EN, 1);
	A(CDPHY_RX_ANA_3, RG_CSI0_CDPHY_16BIT_SEL, 1);
	writel(0x322, b + CDPHY_RX_ANA_SETTING_0);
	A(CDPHY_RX_ANA_14, RG_CSI0_LDO_X26M_EN, 0);
	A(CDPHY_RX_ANA_14, RG_CSI0_LDO_LP_EN, 1);
	A(CDPHY_RX_ANA_3, RG_CSI0_EQ_DES_VREF_SEL, 0x14);
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_EN, 1);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_BW, 3);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_DG0_EN, 1);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_DG1_EN, 0);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_SR0, 1);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_SR1, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_HSMODE_EN, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_HSMODE_EN, 0);
	A(CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_AB_WIDTH, 8);
	A(CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_BC_WIDTH, 8);
	A(CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_CA_WIDTH, 8);
	A(CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_CK_DELAY, 6);
	A(CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_AB_WIDTH, 8);
	A(CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_BC_WIDTH, 8);
	A(CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_CA_WIDTH, 8);
	A(CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_CK_DELAY, 6);
	A(CDPHY_RX_ANA_13, RG_CSI0_CPHY_T0_CDR_SEL_CODE, 6);
	A(CDPHY_RX_ANA_13, RG_CSI0_CPHY_T1_CDR_SEL_CODE, 6);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_IS, 1);
	A(CDPHY_RX_ANA_14, RG_CSI0_CDPHY_EQ_OS_IS, 0);
	A(CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_IS_RDC, 0);
}

static void csi_ana_calibrate(void __iomem *b, bool on)
{
	A(CDPHY_RX_ANA_8, RG_CSI0_L0_T0AB_EQ_OS_CAL_EN, on);
	A(CDPHY_RX_ANA_8, RG_CSI0_L1_T1AB_EQ_OS_CAL_EN, on);
	A(CDPHY_RX_ANA_8, RG_CSI0_L2_T1BC_EQ_OS_CAL_EN, on);
	A(CDPHY_RX_ANA_8, RG_CSI0_XX_T0BC_EQ_OS_CAL_EN, on);
	A(CDPHY_RX_ANA_8, RG_CSI0_XX_T0CA_EQ_OS_CAL_EN, on);
	A(CDPHY_RX_ANA_8, RG_CSI0_XX_T1CA_EQ_OS_CAL_EN, on);
}

static void csi_ana_power(void __iomem *b, bool on)
{
	csi_ana_calibrate(b, false);
	A(CDPHY_RX_ANA_0, RG_CSI0_CDPHY_OS_CAL_RSTB, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_BG_LPF_EN, 0);
	A(CDPHY_RX_ANA_0, RG_CSI0_BG_CORE_EN, 0);
	udelay(200);
	if (!on)
		return;
	A(CDPHY_RX_ANA_0, RG_CSI0_BG_CORE_EN, 1);
	udelay(30);
	A(CDPHY_RX_ANA_0, RG_CSI0_BG_LPF_EN, 1);
	udelay(5);
	A(CDPHY_RX_ANA_0, RG_CSI0_CDPHY_OS_CAL_RSTB, 1);
	udelay(1);
	csi_ana_calibrate(b, true);
	udelay(25);
}

#undef A

static void csi_start_dphy(struct cam_csi *csi)
{
	void __iomem *dphy = CSI_DPHY(csi), *csia = CSI_ANA_A(csi), *csib = CSI_ANA_B(csi);

	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE0_HS_PARAMETER, RG_DPHY_RX_LC0_HS_SETTLE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE1_HS_PARAMETER, RG_DPHY_RX_LC1_HS_SETTLE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE0_HS_PARAMETER, RG_DPHY_RX_LC0_HS_OPTION, 0);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, DPHY_RX_DESKEW_LP11_IDLE_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_ACC_MODE, 0);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE0_HS_PARAMETER, RG_DPHY_RX_LC0_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE0_HS_PARAMETER, RG_DPHY_RX_LC0_HS_PREPARE_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE1_HS_PARAMETER, RG_DPHY_RX_LC1_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE1_HS_PARAMETER, RG_DPHY_RX_LC1_HS_PREPARE_EN, 1);

	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_CSI0_ASYNC_OPTION, 4);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_EN, 1);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_NUM, 6);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_PREPARE_NUM, 3);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_GAP_NUM, 0);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_DESKEW_EN, 1);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_SPLIT_EN, 0);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_0, CSR_ASYNC_FIFO_GATING_SEL, 2);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_0, DPHY_SYNC_INIT_EXTEND_EN, 0);
	csi_ana_setup(csia, true);
	csi_ana_setup(csib, false);
	csi_ana_power(csia, true);
	csi_ana_power(csib, true);

	CAM_FIELD(dphy, DPHY_RX_LANE_EN, DPHY_RX_LC0_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_LANE_EN, DPHY_RX_LC1_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_SETTLE_PARAMETER, CSI_SETTLE);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_TRAIL_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_TRAIL_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_PREPARE_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_LANE0_CTRL, DPHY_RX_DESKEW_L0_DELAY_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD0_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_SETTLE_PARAMETER, CSI_SETTLE);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_TRAIL_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_TRAIL_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_PREPARE_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_LANE1_CTRL, DPHY_RX_DESKEW_L1_DELAY_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD1_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_SETTLE_PARAMETER, CSI_SETTLE);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_TRAIL_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_TRAIL_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_PREPARE_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_LANE2_CTRL, DPHY_RX_DESKEW_L2_DELAY_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD2_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER, RG_CDPHY_RX_LD3_TRIO3_HS_SETTLE_PARAMETER, CSI_SETTLE);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER, RG_CDPHY_RX_LD3_TRIO3_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER, RG_CDPHY_RX_LD3_TRIO3_HS_TRAIL_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER, RG_CDPHY_RX_LD3_TRIO3_HS_TRAIL_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER, RG_CDPHY_RX_LD3_TRIO3_HS_PREPARE_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_LANE3_CTRL, DPHY_RX_DESKEW_L3_DELAY_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD3_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC0_SEL, 2);
	CAM_FIELD(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC1_SEL, 0);
	CAM_FIELD(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD0_SEL, 1);
	CAM_FIELD(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD1_SEL, 3);
	CAM_FIELD(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD2_SEL, 0);
	CAM_FIELD(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD3_SEL, 4);
	CAM_FIELD(csia, CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_FLUSH_EN, 1);
	CAM_FIELD(csia, CDPHY_RX_ASYM_AFIFO_CTRL_0, L1_AFIFO_FLUSH_EN, 1);
	CAM_FIELD(csib, CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_FLUSH_EN, 1);
	CAM_FIELD(csib, CDPHY_RX_ASYM_AFIFO_CTRL_0, L1_AFIFO_FLUSH_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_LANE_SELECT, DPHY_RX_CK_DATA_MUX_EN, 1);
	CAM_FIELD(dphy, DPHY_RX_HS_RX_EN_SW, RG_DPHY_PHY_PN_SWAP_EN, 0);
	CAM_FIELD(dphy, DPHY_DPHYV21_CTRL, RG_DPHY_RX_SYNC_METH_SEL, 1);
	writel(0x31, dphy + DPHY_RX_SPARE0);

	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, DPHY_RX_DESKEW_SW_RST, 1);
	udelay(2);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, DPHY_RX_DESKEW_SW_RST, 0);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_INITIAL_SETUP, 0);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_CODE_UNIT_SEL, 2);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_DELAY_APPLY_OPT, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_DATA_SEL, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_APPLY_SEL, 0);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_TIMING_CTRL, RG_DPHY_RX_DESKEW_SETUP_CNT, 1);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_TIMING_CTRL, RG_DPHY_RX_DESKEW_HOLD_CNT, 0x66666666);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_TIMING_CTRL, RG_DPHY_RX_INITIAL_DESKEW_DETECT_CNT, 2);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_TIMING_CTRL, RG_DPHY_RX_PERIODIC_DESKEW_DETECT_CNT, 0);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_LANE_SWAP, RG_APPLY_ONLY_1ST_PAT, 1);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE_SYNC_DETECT_DESKEW, RG_DPHY_RX_LD_SYNC_SEQ_PAT_DESKEW, 0xff);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE_SYNC_DETECT_DESKEW, RG_DPHY_RX_LD_SYNC_SEQ_MASK_DESKEW, 0);
	CAM_FIELD(dphy, DPHY_RX_DESKEW_TIMING_CTRL, RG_DPHY_RX_DESKEW_CMPLENGTH, 3);
	CAM_FIELD(dphy, DPHY_DPHYV21_CTRL, RG_DPHYALP_EN, 0);
	CAM_FIELD(dphy, DPHY_DPHYV21_CTRL, RG_DPHYALP_HSRX_EN_SEL, 0);
}

static void csi_start_cphy(struct cam_csi *csi)
{
	void __iomem *dphy = CSI_DPHY(csi), *csia = CSI_ANA_A(csi), *csib = CSI_ANA_B(csi);
	void __iomem *cphy = CSI_CPHY(csi), *mac = CSI_MAC(csi);

	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_CSI0_ASYNC_OPTION, 0xc);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_EN, 1);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_NUM, 6);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_GAP_NUM, 1);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_PREPARE_NUM, 0);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_DESKEW_EN, 1);
	CAM_FIELD(csia, CDPHY_RX_ANA_SETTING_1, RG_SPLIT_EN, 0);

	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_SETTLE_PARAMETER, CSI_SETTLE_CPHY);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_TRAIL_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_TRAIL_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_SETTLE_PARAMETER, CSI_SETTLE_CPHY);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_TRAIL_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_TRAIL_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_SETTLE_PARAMETER, CSI_SETTLE_CPHY);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_PREPARE_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_TRAIL_PARAMETER, 0);
	CAM_FIELD(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_TRAIL_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE0_HS_PARAMETER, RG_DPHY_RX_LC0_HS_PREPARE_EN, 0);
	CAM_FIELD(dphy, DPHY_RX_CLOCK_LANE1_HS_PARAMETER, RG_DPHY_RX_LC1_HS_PREPARE_EN, 0);
	CAM_FIELD(cphy, CPHY_RX_DETECT_CTRL_POST, RG_CPHY_RX_DATA_VALID_POST_EN, 1);

	csi_ana_setup_cphy(csia);
	csi_ana_setup_cphy(csib);
	csi_ana_power(csia, true);
	csi_ana_power(csib, true);

	CAM_FIELD(cphy, CPHY_RX_CTRL, CPHY_RX_TR0_LPRX_EN, 1);
	CAM_FIELD(cphy, CPHY_RX_CTRL, CPHY_RX_TR1_LPRX_EN, 1);
	CAM_FIELD(cphy, CPHY_RX_CTRL, CPHY_RX_TR2_LPRX_EN, 1);
	CAM_FIELD(cphy, CPHY_VALID_PIPE_EN, CPHY_TRIO0_VALID_PIPE_EN, 1);
	CAM_FIELD(cphy, CPHY_VALID_PIPE_EN, CPHY_TRIO1_VALID_PIPE_EN, 1);
	CAM_FIELD(cphy, CPHY_VALID_PIPE_EN, CPHY_TRIO2_VALID_PIPE_EN, 1);
	writel(0x31, dphy + DPHY_RX_SPARE0);
	/* The C-PHY sensors of this phone send lines without a low power pause between them (LRTE) */
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_LRTE_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL2, RG_RESYNC_LRTE_PKT_HSRST, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL2, RG_RESYNC_LRTE_WPTR_LENGTH, 2);
	CAM_FIELD(cphy, CPHY_POST_ENCODE, CPHY_POST_ENCODE_EN, 1);
	CAM_FIELD(cphy, CPHY_POST_ENCODE, CPHY_POST_REPLACE_EN, 1);
	CAM_FIELD(cphy, CPHY_RX_CAL_ALP_CTRL, RG_CPHY_ALP_EN, 0);
	writel(~0, cphy + CPHY_RX_IRQ_CLR);
}

static void csi_start(struct cam_csi *csi)
{
	struct mt6993_cam *cam = csi->cam;
	void __iomem *dphy = CSI_DPHY(csi), *mac = CSI_MAC(csi), *mtop = CSI_MAC_TOP(csi);
	void __iomem *csia = CSI_ANA_A(csi), *csib = CSI_ANA_B(csi);
	int split = csi->port * 2;

	csi_ana_init(csia);
	csi_ana_init(csib);

	CAM_FIELD(mtop, CSIRX_MAC_TOP_CTRL, RG_8PIX_SHARE_16PIX_DATA, 0);
	CAM_FIELD(mtop, CSIRX_MAC_TOP_PHY_CTRL_CSI0, RG_PHY_SENINF_MUX0_CPHY_MODE, 0);
	CAM_FIELD(mtop, CSIRX_MAC_TOP_PHY_CTRL_CSI0, PHY_SENINF_MUX0_CPHY_EN, csi->cphy);
	CAM_FIELD(mtop, CSIRX_MAC_TOP_PHY_CTRL_CSI0, PHY_SENINF_MUX0_DPHY_EN, !csi->cphy);

	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_CPHY_SEL, csi->cphy);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_8_16_PIXEL_SEL, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_ECC_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_B2P_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_IMG_PACKET_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_SPEC_V2P0_SEL, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_MULTI_FRAME_VLD_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_VS_OUTPUT_MODE, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_VS_OUTPUT_LEN_SEL, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_VS_1T, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_OPT, RG_CSI2_EARLY_VSYNC, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_CYCLE_CNT, 0x1f);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_CYCLE_CNT_OPT, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_EN, CSI2_LANE3_EN, !csi->cphy);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_EN, CSI2_LANE2_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_EN, CSI2_LANE1_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_EN, CSI2_LANE0_EN, 1);
	writel(0x80000000, mac + CSIRX_MAC_CSI2_IRQ_EN);	/* status clears by writing, no interrupt */
	CAM_FIELD(mac, CSIRX_MAC_CSI2_DBG_CTRL, RG_CSI2_DBG_PACKET_CNT_EN, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_DMY_CYCLE, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_DMY_CNT, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_DMY_EN, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL2, RG_WC_DUMMY_VALID_EN, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_HDR_MODE_0, RG_CSI2_HEADER_MODE, csi->cphy ? 2 : 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_HDR_MODE_0, RG_CSI2_HEADER_LEN, csi->cphy ? CSI_HEADER_CPHY : 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_SIZE_CHK_CTRL0, RG_CSI2_CHK_VC_SEL_SET0, 0);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_SIZE_CHK_CTRL0, RG_CSI2_CHK_DT_SEL_SET0, 0x2b);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_SIZE_CHK_CTRL0, RG_CSI2_CHK_VC_EN_SET0, 1);
	CAM_FIELD(mac, CSIRX_MAC_CSI2_SIZE_CHK_CTRL0, RG_CSI2_CHK_DT_EN_SET0, 1);
	writel(CSI_DT_RAW10 << 16 | 1 << 4 | 1, mac + CSIRX_MAC_CSI2_S0_DI_CTRL);

	/* Both analog halves form one port, which feeds the async stage of the same number. */
	writel(readl(cam->seninf + ASYNC_SPLIT) & ~(3 << split), cam->seninf + ASYNC_SPLIT);
	writel(readl(cam->cam_main + CAM_MAIN_AFIFO_SPLIT) & ~(3 << split),
	       cam->cam_main + CAM_MAIN_AFIFO_SPLIT);
	writel((readl(cam->seninf + ASYNC_CFG) & ~BIT(csi->port)) | BIT(24 + csi->port),
	       cam->seninf + ASYNC_CFG);

	if (csi->cphy)
		csi_start_cphy(csi);
	else
		csi_start_dphy(csi);
	writel(~0, dphy + DPHY_RX_IRQ_CLR);
	writel(~0, mac + CSIRX_MAC_CSI2_IRQ_STATUS);
}

static void csi_stop(struct cam_csi *csi)
{
	u32 mac = readl(CSI_MAC(csi) + CSIRX_MAC_CSI2_IRQ_STATUS);

	/* bits 4 and 6: header and data checksum errors */
	if (mac & (BIT(4) | BIT(6)) || readl(CSI_DPHY(csi) + DPHY_RX_IRQ_STATUS))
		dev_warn(csi->cam->dev, "link errors: packets %08x, lanes %08x\n", mac,
			 readl(CSI_DPHY(csi) + DPHY_RX_IRQ_STATUS));
	csi_ana_power(CSI_ANA_A(csi), false);
	csi_ana_power(CSI_ANA_B(csi), false);
}

/* Receiver sub-device */

static inline struct cam_csi *sd_to_csi(struct v4l2_subdev *sd)
{
	return container_of(sd, struct cam_csi, sd);
}

static int csi_enable_streams(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
			      u32 pad, u64 streams)
{
	struct cam_csi *csi = sd_to_csi(sd);
	int ret;

	csi_start(csi);
	ret = v4l2_subdev_enable_streams(csi->sensor, csi->sensor_pad, BIT_ULL(0));
	if (ret)
		csi_stop(csi);
	return ret;
}

static int csi_disable_streams(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
			       u32 pad, u64 streams)
{
	struct cam_csi *csi = sd_to_csi(sd);
	int ret;

	ret = v4l2_subdev_disable_streams(csi->sensor, csi->sensor_pad, BIT_ULL(0));
	msleep(50);		/* the sensor finishes its frame */
	csi_stop(csi);
	return ret;
}

static int csi_enum_mbus_code(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
			      struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->pad == 1) {
		if (code->index)
			return -EINVAL;
		code->code = v4l2_subdev_state_get_format(state, 0)->code;
		return 0;
	}
	if (code->index >= ARRAY_SIZE(cam_formats))
		return -EINVAL;
	code->code = cam_formats[code->index].code;
	return 0;
}

static int csi_enum_frame_size(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
			       struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index || !cam_format_by_code(fse->code))
		return -EINVAL;
	if (fse->pad == 1) {
		const struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 1);

		fse->min_width = fse->max_width = fmt->width;
		fse->min_height = fse->max_height = fmt->height;
		return 0;
	}
	fse->min_width = CAM_MIN_WIDTH;
	fse->max_width = CAM_MAX_WIDTH;
	fse->min_height = CAM_MIN_HEIGHT;
	fse->max_height = CAM_MAX_HEIGHT;
	return 0;
}

static int csi_set_fmt(struct v4l2_subdev *sd, const struct v4l2_subdev_client_info *ci,
		       struct v4l2_subdev_state *state, struct v4l2_subdev_format *format)
{
	struct v4l2_mbus_framefmt *fmt = &format->format;

	if (format->pad == 1)
		return v4l2_subdev_get_fmt(sd, state, format);
	if (format->which == V4L2_SUBDEV_FORMAT_ACTIVE && v4l2_subdev_is_streaming(sd))
		return -EBUSY;

	if (!cam_format_by_code(fmt->code))
		fmt->code = cam_formats[0].code;
	v4l_bound_align_image(&fmt->width, CAM_MIN_WIDTH, CAM_MAX_WIDTH, 3,
			      &fmt->height, CAM_MIN_HEIGHT, CAM_MAX_HEIGHT, 1, 0);
	fmt->field = V4L2_FIELD_NONE;
	*v4l2_subdev_state_get_format(state, 0) = *fmt;
	*v4l2_subdev_state_get_format(state, 1) = *fmt;
	return 0;
}

static int csi_init_state(struct v4l2_subdev *sd, struct v4l2_subdev_state *state)
{
	struct v4l2_mbus_framefmt fmt = {
		.width = CAM_DEF_WIDTH,
		.height = CAM_DEF_HEIGHT,
		.code = MEDIA_BUS_FMT_SGRBG10_1X10,
		.field = V4L2_FIELD_NONE,
		.colorspace = V4L2_COLORSPACE_SRGB,
		.quantization = V4L2_QUANTIZATION_FULL_RANGE,
		.xfer_func = V4L2_XFER_FUNC_NONE,
	};

	*v4l2_subdev_state_get_format(state, 0) = fmt;
	*v4l2_subdev_state_get_format(state, 1) = fmt;
	return 0;
}

static const struct v4l2_subdev_pad_ops csi_pad_ops = {
	.enum_mbus_code = csi_enum_mbus_code,
	.enum_frame_size = csi_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = csi_set_fmt,
	.enable_streams = csi_enable_streams,
	.disable_streams = csi_disable_streams,
};

static const struct v4l2_subdev_ops csi_ops = {
	.pad = &csi_pad_ops,
};

static const struct v4l2_subdev_internal_ops csi_internal_ops = {
	.init_state = csi_init_state,
};

static const struct media_entity_operations csi_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

/* Capture into memory */

/* Give the hardware the buffer for the frame after the current one. Called with buf_lock held. */
static void cam_arm(struct mt6993_cam *cam)
{
	struct cam_buffer *buf;
	dma_addr_t addr;

	if (cam->next || list_empty(&cam->pending))
		return;
	buf = list_first_entry(&cam->pending, struct cam_buffer, list);
	list_del(&buf->list);
	addr = vb2_dma_contig_plane_dma_addr(&buf->vb.vb2_buf, 0);
	writel(upper_32_bits(addr), cam->sv + SV_DMA_ADDR_HI);
	writel(lower_32_bits(addr), cam->sv + SV_DMA_ADDR);
	writel(SV_FBC0_EN | SV_FBC0_RCNT_INC, cam->sv + SV_FBC0);
	cam->next = buf;
}

static void cam_buffer_done(struct mt6993_cam *cam, struct cam_buffer *buf, enum vb2_buffer_state state)
{
	buf->vb.sequence = cam->sequence;
	buf->vb.field = V4L2_FIELD_NONE;
	vb2_buffer_done(&buf->vb.vb2_buf, state);
}

static irqreturn_t cam_irq(int irq, void *data)
{
	struct mt6993_cam *cam = data;
	u32 done, sof, err;

	/* Both lines come here, possibly on two CPUs: one of them handles all that is pending. */
	spin_lock(&cam->buf_lock);
	done = readl(cam->sv + SV_DONE);
	sof = readl(cam->sv + SV_SOF);
	err = readl(cam->sv + SV_ERR);
	writel(done, cam->sv + SV_DONE);
	writel(sof, cam->sv + SV_SOF);
	writel(err, cam->sv + SV_ERR);
	if (err & (SV_ERR_SRAM_FULL | SV_ERR_GRAB | SV_ERR_OVERRUN | SV_ERR_DB_LOAD)) {
		cam->frame_error = true;
		cam->error_bits |= err;
		if (cam->active)
			cam->errors++;
	}

	/* The end of one frame and the start of the next can arrive together: end first. */
	if (done & SV_DONE_TAG0 && cam->active) {
		cam_buffer_done(cam, cam->active,
				cam->frame_error ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
		cam->active = NULL;
	}
	if (sof & SV_SOF_TAG0) {
		cam->sequence++;
		cam->frame_error = false;
		if (cam->active) {	/* never finished */
			cam->errors++;
			cam_buffer_done(cam, cam->active, VB2_BUF_STATE_ERROR);
			cam->active = NULL;
		}
		if (cam->next && readl(cam->sv + SV_INNER + SV_DMA_ADDR) ==
		    lower_32_bits(vb2_dma_contig_plane_dma_addr(&cam->next->vb.vb2_buf, 0))) {
			cam->active = cam->next;
			cam->active->vb.vb2_buf.timestamp = ktime_get_ns();
			cam->next = NULL;
		} else {
			cam->dropped++;
		}
		cam_arm(cam);
	}
	spin_unlock(&cam->buf_lock);
	return IRQ_HANDLED;
}

static void cam_capture_start(struct mt6993_cam *cam)
{
	void __iomem *sv = cam->sv, *omux = cam->omux;

	writel(0, sv + SV_DCM_DIS);
	writel(1, sv + SV_SW_CTL);
	udelay(10);
	writel(0, sv + SV_SW_CTL);
	writel(SV_REQUEST_ON, sv + SV_DDR_CFG);
	writel(SV_REQUEST_ON, sv + SV_BW_QOS_CFG);
	writel(0x81110000, sv + SV_DMA_CON(3));	/* memory request priorities */
	writel(0x86660555, sv + SV_DMA_CON(2));
	writel(0x14440333, sv + SV_DMA_CON(1));
	writel(0x12220111, sv + SV_DMA_CON(0));

	writel(0, sv + SV_DB_CTL);		/* settings below apply at once */
	writel(1, sv + SV_GROUP_TAG0);
	writel(1, sv + SV_LAST_TAG);
	writel(1, sv + SV_FIRST_TAG);
	writel(cam->pix.width << 16, sv + SV_GRAB_PXL);
	writel(cam->pix.height << 16, sv + SV_GRAB_LIN);
	writel(SV_FORMAT_RAW10 | SV_FORMAT_UNPACK, sv + SV_FORMAT);
	writel(cam->pix.bytesperline << 16 | 0x1f, sv + SV_DMA_BASIC);
	writel(SV_FBC0_EN, sv + SV_FBC0);
	writel(1, sv + SV_DMA_EN);

	writel(~0, sv + SV_DONE);
	writel(~0, sv + SV_ERR);
	writel(~0, sv + SV_SOF);
	writel(~0, sv + SV_CHANNEL);
	writel(SV_DONE_TAG0, sv + SV_DONE_EN);
	writel(SV_ERR_SRAM_FULL | SV_ERR_GRAB | SV_ERR_OVERRUN | SV_ERR_DB_LOAD, sv + SV_ERR_EN);
	writel(SV_SOF_TAG0, sv + SV_SOF_EN);
	writel(0, sv + SV_CHANNEL_EN);

	enable_irq(cam->irq[0]);
	enable_irq(cam->irq[1]);

	writel(SV_DB_EN, sv + SV_DB_CTL);	/* from here at the next frame start */
	writel(SV_SEN_SUB_EN | SV_SEN_16_PIXELS | SV_SEN_CMOS_EN, sv + SV_SEN_MODE);
	writel(1, sv + SV_VF_CON);

	/* port -> output stage 0 -> CAMSV A */
	writel(0x3f, cam->seninf + SENINF_ASYNC_CG);
	writel(0x3ff, cam->seninf + SENINF_OMUX_CG);
	writel(0x21001000, omux + OMUX_CFG_CTRL);
	writel(OMUX_PATH_16_PIXELS, omux + OMUX_PATH_CFG);
	writel(cam->csi->port << 4, omux + OMUX_SOURCE_0);
	writel(cam->csi->port << 4, omux + OMUX_SRC_SEL);
	writel(0, omux + OMUX_IRQ_EN);
	writel(CSI_DT_RAW10 << 16 | 1, omux + OMUX_FILTER_0);
	writel((cam->pix.height - 1) << 16 | (cam->pix.width * 10 / 8 - 1), omux + OMUX_SIZE_0);
	writel(OMUX_FORMAT_RAW10, omux + OMUX_FORMAT_0);
	writel(0, omux + OMUX_SOURCE_1);
	writel(1, omux + OMUX_CFG_RDY);
	writel(1, omux + OMUX_CFG_DONE);
}

/* The sensor is already quiet. */
static void cam_capture_stop(struct mt6993_cam *cam)
{
	void __iomem *sv = cam->sv;
	u32 val;

	writel(0, sv + SV_DONE_EN);
	writel(0, sv + SV_ERR_EN);
	writel(0, sv + SV_SOF_EN);
	disable_irq(cam->irq[0]);
	disable_irq(cam->irq[1]);

	writel(1, sv + SV_DCM_DIS);
	writel(SV_SEN_SUB_EN | SV_SEN_FLUSH | SV_SEN_16_PIXELS | SV_SEN_CMOS_EN, sv + SV_SEN_MODE);
	writel(0, sv + SV_VF_CON);
	usleep_range(1000, 2000);
	writel(0, sv + SV_SEN_MODE);
	writel(0, sv + SV_DMA_RESET);
	writel(1, sv + SV_DMA_RESET);
	/* memory must not be given back while the writer is busy */
	if (readl_poll_timeout(sv + SV_DMA_RESET, val, val & BIT(1), 10, 100000))
		dev_err(cam->dev, "memory writer did not stop\n");
	writel(0, sv + SV_DMA_EN);
	writel(0, sv + SV_FBC0);
	writel(1, sv + SV_SW_CTL);
	writel(0, sv + SV_DMA_RESET);
	writel(0, sv + SV_SW_CTL);
}

static int cam_queue_setup(struct vb2_queue *q, unsigned int *nbufs, unsigned int *nplanes,
			   unsigned int sizes[], struct device *alloc_devs[])
{
	struct mt6993_cam *cam = vb2_get_drv_priv(q);

	if (*nplanes)
		return sizes[0] < cam->pix.sizeimage ? -EINVAL : 0;
	*nplanes = 1;
	sizes[0] = cam->pix.sizeimage;
	return 0;
}

static int cam_buf_prepare(struct vb2_buffer *vb)
{
	struct mt6993_cam *cam = vb2_get_drv_priv(vb->vb2_queue);

	if (vb2_plane_size(vb, 0) < cam->pix.sizeimage)
		return -EINVAL;
	vb2_set_plane_payload(vb, 0, cam->pix.sizeimage);
	return 0;
}

static void cam_buf_queue(struct vb2_buffer *vb)
{
	struct mt6993_cam *cam = vb2_get_drv_priv(vb->vb2_queue);
	struct cam_buffer *buf = container_of(to_vb2_v4l2_buffer(vb), struct cam_buffer, vb);
	unsigned long flags;

	spin_lock_irqsave(&cam->buf_lock, flags);
	list_add_tail(&buf->list, &cam->pending);
	/* While streaming the frame start interrupt takes it: arming here could split a frame. */
	spin_unlock_irqrestore(&cam->buf_lock, flags);
}

static void cam_return_buffers(struct mt6993_cam *cam, enum vb2_buffer_state state)
{
	struct cam_buffer *buf, *tmp;
	unsigned long flags;

	spin_lock_irqsave(&cam->buf_lock, flags);
	if (cam->active)
		vb2_buffer_done(&cam->active->vb.vb2_buf, state);
	if (cam->next)
		vb2_buffer_done(&cam->next->vb.vb2_buf, state);
	cam->active = NULL;
	cam->next = NULL;
	list_for_each_entry_safe(buf, tmp, &cam->pending, list) {
		list_del(&buf->list);
		vb2_buffer_done(&buf->vb.vb2_buf, state);
	}
	spin_unlock_irqrestore(&cam->buf_lock, flags);
}

static int cam_start_streaming(struct vb2_queue *q, unsigned int count)
{
	struct mt6993_cam *cam = vb2_get_drv_priv(q);
	struct media_pad *remote;
	unsigned long flags;
	int ret;

	ret = video_device_pipeline_alloc_start(&cam->vdev);
	if (ret)
		goto err_buffers;
	/* Exactly one link can be enabled: see cam_link_setup() */
	remote = media_pad_remote_pad_first(&cam->vdev_pad);
	if (!remote) {
		ret = -ENOLINK;
		goto err_pipeline;
	}
	cam->csi = sd_to_csi(media_entity_to_v4l2_subdev(remote->entity));
	ret = cam_power_on(cam);
	if (ret)
		goto err_pipeline;

	cam->sequence = ~0U;
	cam->errors = 0;
	cam->error_bits = 0;
	cam->dropped = 0;
	cam_capture_start(cam);
	spin_lock_irqsave(&cam->buf_lock, flags);
	cam_arm(cam);
	spin_unlock_irqrestore(&cam->buf_lock, flags);

	ret = v4l2_subdev_enable_streams(&cam->csi->sd, 1, BIT_ULL(0));
	if (ret)
		goto err_capture;
	return 0;

err_capture:
	cam_capture_stop(cam);
	cam_power_off(cam);
err_pipeline:
	video_device_pipeline_stop(&cam->vdev);
err_buffers:
	cam_return_buffers(cam, VB2_BUF_STATE_QUEUED);
	return ret;
}

static void cam_stop_streaming(struct vb2_queue *q)
{
	struct mt6993_cam *cam = vb2_get_drv_priv(q);

	v4l2_subdev_disable_streams(&cam->csi->sd, 1, BIT_ULL(0));
	cam_capture_stop(cam);
	cam_power_off(cam);
	video_device_pipeline_stop(&cam->vdev);
	cam_return_buffers(cam, VB2_BUF_STATE_ERROR);
	dev_dbg(cam->dev, "%u frames, %u with errors, %u without a buffer\n",
		cam->sequence + 1, cam->errors, cam->dropped);
	if (cam->errors)
		dev_warn(cam->dev, "%u of %u frames had errors (%08x), %u without a buffer\n",
			 cam->errors, cam->sequence + 1, cam->error_bits, cam->dropped);
}

static const struct vb2_ops cam_queue_ops = {
	.queue_setup = cam_queue_setup,
	.buf_prepare = cam_buf_prepare,
	.buf_queue = cam_buf_queue,
	.start_streaming = cam_start_streaming,
	.stop_streaming = cam_stop_streaming,
};

/* Video node */

static int cam_querycap(struct file *file, void *priv, struct v4l2_capability *cap)
{
	strscpy(cap->driver, "mt6993-camera");
	strscpy(cap->card, "MT6993 camera");
	return 0;
}

static int cam_enum_fmt(struct file *file, void *priv, struct v4l2_fmtdesc *f)
{
	const struct cam_format *fmt;

	if (f->mbus_code) {
		fmt = cam_format_by_code(f->mbus_code);
		if (f->index || !fmt)
			return -EINVAL;
	} else {
		if (f->index >= ARRAY_SIZE(cam_formats))
			return -EINVAL;
		fmt = &cam_formats[f->index];
	}
	f->pixelformat = fmt->fourcc;
	return 0;
}

static int cam_enum_framesizes(struct file *file, void *priv, struct v4l2_frmsizeenum *fsize)
{
	if (fsize->index || !cam_format_by_fourcc(fsize->pixel_format))
		return -EINVAL;
	fsize->type = V4L2_FRMSIZE_TYPE_STEPWISE;
	fsize->stepwise = (struct v4l2_frmsize_stepwise){
		CAM_MIN_WIDTH, CAM_MAX_WIDTH, 8, CAM_MIN_HEIGHT, CAM_MAX_HEIGHT, 2
	};
	return 0;
}

static void cam_adjust_format(struct v4l2_pix_format *pix)
{
	if (!cam_format_by_fourcc(pix->pixelformat))
		pix->pixelformat = cam_formats[0].fourcc;
	v4l_bound_align_image(&pix->width, CAM_MIN_WIDTH, CAM_MAX_WIDTH, 3,
			      &pix->height, CAM_MIN_HEIGHT, CAM_MAX_HEIGHT, 1, 0);
	pix->bytesperline = ALIGN(pix->width * 2, 256);
	pix->sizeimage = pix->bytesperline * pix->height;
	pix->field = V4L2_FIELD_NONE;
	pix->colorspace = V4L2_COLORSPACE_SRGB;
	pix->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	pix->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	pix->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int cam_g_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct mt6993_cam *cam = video_drvdata(file);

	f->fmt.pix = cam->pix;
	return 0;
}

static int cam_try_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	cam_adjust_format(&f->fmt.pix);
	return 0;
}

static int cam_s_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct mt6993_cam *cam = video_drvdata(file);

	if (vb2_is_busy(&cam->queue))
		return -EBUSY;
	cam_adjust_format(&f->fmt.pix);
	cam->pix = f->fmt.pix;
	return 0;
}

static const struct v4l2_ioctl_ops cam_ioctl_ops = {
	.vidioc_querycap = cam_querycap,
	.vidioc_enum_fmt_vid_cap = cam_enum_fmt,
	.vidioc_enum_framesizes = cam_enum_framesizes,
	.vidioc_g_fmt_vid_cap = cam_g_fmt,
	.vidioc_try_fmt_vid_cap = cam_try_fmt,
	.vidioc_s_fmt_vid_cap = cam_s_fmt,
	.vidioc_reqbufs = vb2_ioctl_reqbufs,
	.vidioc_create_bufs = vb2_ioctl_create_bufs,
	.vidioc_prepare_buf = vb2_ioctl_prepare_buf,
	.vidioc_querybuf = vb2_ioctl_querybuf,
	.vidioc_qbuf = vb2_ioctl_qbuf,
	.vidioc_dqbuf = vb2_ioctl_dqbuf,
	.vidioc_expbuf = vb2_ioctl_expbuf,
	.vidioc_streamon = vb2_ioctl_streamon,
	.vidioc_streamoff = vb2_ioctl_streamoff,
	.vidioc_subscribe_event = v4l2_ctrl_subscribe_event,
	.vidioc_unsubscribe_event = v4l2_event_unsubscribe,
};

static const struct v4l2_file_operations cam_fops = {
	.owner = THIS_MODULE,
	.open = v4l2_fh_open,
	.release = vb2_fop_release,
	.unlocked_ioctl = video_ioctl2,
	.mmap = vb2_fop_mmap,
	.poll = vb2_fop_poll,
};

static int cam_link_validate(struct media_link *link)
{
	struct video_device *vdev = media_entity_to_video_device(link->sink->entity);
	struct mt6993_cam *cam = video_get_drvdata(vdev);
	struct v4l2_subdev *sd = media_entity_to_v4l2_subdev(link->source->entity);
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_ACTIVE,
		.pad = link->source->index,
	};
	const struct cam_format *cf;
	int ret;

	ret = v4l2_subdev_call_state_active(sd, pad, get_fmt, &fmt);
	if (ret)
		return ret;
	cf = cam_format_by_code(fmt.format.code);
	if (!cf || cf->fourcc != cam->pix.pixelformat || fmt.format.width != cam->pix.width ||
	    fmt.format.height != cam->pix.height)
		return -EPIPE;
	return 0;
}

/*
 * One camera at a time: turning a link on turns the other one off, which fails while that one
 * streams. Refusing instead would lock out libcamera, which reads the links only once and does
 * not notice when another program changes them. Called with the graph mutex held.
 */
static int cam_link_setup(struct media_entity *entity, const struct media_pad *local,
			  const struct media_pad *remote, u32 flags)
{
	struct media_link *link;
	int ret;

	if (!(flags & MEDIA_LNK_FL_ENABLED))
		return 0;
	list_for_each_entry(link, &entity->links, list) {
		if (link->sink != local || link->source == remote ||
		    !(link->flags & MEDIA_LNK_FL_ENABLED))
			continue;
		ret = __media_entity_setup_link(link, link->flags & ~MEDIA_LNK_FL_ENABLED);
		if (ret)
			return ret;
	}
	return 0;
}

static const struct media_entity_operations cam_vdev_entity_ops = {
	.link_setup = cam_link_setup,
	.link_validate = cam_link_validate,
};

/* Set-up */

static int cam_notify_bound(struct v4l2_async_notifier *notifier, struct v4l2_subdev *sd,
			    struct v4l2_async_connection *asc)
{
	struct mt6993_cam *cam = container_of(notifier, struct mt6993_cam, notifier);
	struct cam_csi *csi = container_of(asc, struct cam_async, asc)->csi;
	int pad, ret;

	pad = media_entity_get_fwnode_pad(&sd->entity, sd->fwnode, MEDIA_PAD_FL_SOURCE);
	if (pad < 0)
		return pad;
	csi->sensor = sd;
	csi->sensor_pad = pad;
	ret = media_create_pad_link(&sd->entity, pad, &csi->sd.entity, 0,
				    MEDIA_LNK_FL_ENABLED | MEDIA_LNK_FL_IMMUTABLE);
	if (ret)
		return ret;
	/* Here and not when all are there: a missing camera must not stop the others. */
	return v4l2_device_register_subdev_nodes(&cam->v4l2_dev);
}

static const struct v4l2_async_notifier_operations cam_notify_ops = {
	.bound = cam_notify_bound,
};

static void cam_csi_remove(struct mt6993_cam *cam)
{
	int i;

	for (i = 0; i < CSI_PORTS; i++) {
		struct cam_csi *csi = cam->csis[i];

		if (!csi || !csi->registered)
			continue;
		v4l2_device_unregister_subdev(&csi->sd);
		v4l2_subdev_cleanup(&csi->sd);
		media_entity_cleanup(&csi->sd.entity);
		csi->registered = false;
	}
}

static int cam_csi_add(struct mt6993_cam *cam, struct fwnode_handle *ep, u32 port)
{
	struct v4l2_fwnode_endpoint bus = { .bus_type = V4L2_MBUS_UNKNOWN };
	struct v4l2_subdev *sd;
	struct cam_async *asc;
	struct cam_csi *csi;
	int ret;

	ret = v4l2_fwnode_endpoint_parse(ep, &bus);
	if (ret || !((bus.bus_type == V4L2_MBUS_CSI2_DPHY && bus.bus.mipi_csi2.num_data_lanes == 4) ||
		     (bus.bus_type == V4L2_MBUS_CSI2_CPHY && bus.bus.mipi_csi2.num_data_lanes == 3)))
		return dev_err_probe(cam->dev, -EINVAL, "port %u: only 4 D-PHY lanes or 3 C-PHY trios work\n",
				     port);

	csi = devm_kzalloc(cam->dev, sizeof(*csi), GFP_KERNEL);
	if (!csi)
		return -ENOMEM;
	csi->cam = cam;
	csi->port = port;
	csi->cphy = bus.bus_type == V4L2_MBUS_CSI2_CPHY;
	cam->csis[port] = csi;

	sd = &csi->sd;
	v4l2_subdev_init(sd, &csi_ops);
	sd->internal_ops = &csi_internal_ops;
	sd->dev = cam->dev;
	sd->owner = THIS_MODULE;
	sd->flags = V4L2_SUBDEV_FL_HAS_DEVNODE;
	sd->entity.function = MEDIA_ENT_F_VID_IF_BRIDGE;
	sd->entity.ops = &csi_entity_ops;
	snprintf(sd->name, sizeof(sd->name), "mt6993-csi%u", port);
	csi->pads[0].flags = MEDIA_PAD_FL_SINK | MEDIA_PAD_FL_MUST_CONNECT;
	csi->pads[1].flags = MEDIA_PAD_FL_SOURCE | MEDIA_PAD_FL_MUST_CONNECT;
	ret = media_entity_pads_init(&sd->entity, 2, csi->pads);
	if (ret)
		return ret;
	ret = v4l2_subdev_init_finalize(sd);
	if (ret)
		goto err_entity;
	ret = v4l2_device_register_subdev(&cam->v4l2_dev, sd);
	if (ret)
		goto err_state;
	csi->registered = true;

	asc = v4l2_async_nf_add_fwnode_remote(&cam->notifier, ep, struct cam_async);
	if (IS_ERR(asc))
		return PTR_ERR(asc);	/* cam_csi_remove() cleans up */
	asc->csi = csi;
	return 0;

err_state:
	v4l2_subdev_cleanup(sd);
err_entity:
	media_entity_cleanup(&sd->entity);
	return ret;
}

/* The port numbers in the device tree are the CSI ports */
static int cam_parse_dt(struct mt6993_cam *cam)
{
	int found = 0, ret;
	u32 port;

	for (port = 0; port < CSI_PORTS; port++) {
		struct fwnode_handle *ep;

		ep = fwnode_graph_get_endpoint_by_id(dev_fwnode(cam->dev), port, 0, 0);
		if (!ep)
			continue;
		ret = cam_csi_add(cam, ep, port);
		fwnode_handle_put(ep);
		if (ret)
			return ret;
		found++;
	}
	return found ? 0 : dev_err_probe(cam->dev, -ENXIO, "no sensor in the device tree\n");
}

static int cam_map(struct platform_device *pdev, struct mt6993_cam *cam)
{
	const struct { const char *name; void __iomem **base; } map[] = {
		{ "camsv", &cam->sv }, { "seninf", &cam->seninf }, { "outmux", &cam->omux },
		{ "csi", &cam->csi_base }, { "cam-main", &cam->cam_main }, { "voter", &cam->voter },
		{ "cksys-mm", &cam->cksys },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(map); i++) {
		struct resource *res = platform_get_resource_byname(pdev, IORESOURCE_MEM, map[i].name);

		/* not reserved: the voter is shared with the display */
		*map[i].base = res ? devm_ioremap(&pdev->dev, res->start, resource_size(res)) : NULL;
		if (!*map[i].base)
			return dev_err_probe(&pdev->dev, -EINVAL, "registers %s\n", map[i].name);
	}
	return 0;
}

static int cam_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct video_device *vdev;
	struct mt6993_cam *cam;
	struct vb2_queue *q;
	u32 flags = MEDIA_LNK_FL_ENABLED;
	int i, ret;

	cam = devm_kzalloc(dev, sizeof(*cam), GFP_KERNEL);
	if (!cam)
		return -ENOMEM;
	cam->dev = dev;
	platform_set_drvdata(pdev, cam);
	mutex_init(&cam->lock);
	spin_lock_init(&cam->buf_lock);
	INIT_LIST_HEAD(&cam->pending);

	ret = cam_map(pdev, cam);
	if (ret)
		return ret;
	/* the camera IOMMU is off, the writer takes 34-bit physical addresses */
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(34));
	if (ret)
		return ret;
	vb2_dma_contig_set_max_seg_size(dev, DMA_BIT_MASK(32));
	ret = devm_of_reserved_mem_device_init(dev);
	if (ret && ret != -ENODEV)
		return dev_err_probe(dev, ret, "memory region\n");
	/* The handler reads registers that need power: on only while a camera runs. */
	for (i = 0; i < 2; i++) {
		cam->irq[i] = platform_get_irq(pdev, i);
		if (cam->irq[i] < 0)
			return cam->irq[i];
		ret = devm_request_irq(dev, cam->irq[i], cam_irq, IRQF_NO_AUTOEN, "mt6993-camera", cam);
		if (ret)
			return ret;
	}

	strscpy(cam->mdev.model, "MT6993 camera");
	/* The name libcamera has in its list for MediaTek's sensor interface */
	strscpy(cam->mdev.driver_name, "mtk-seninf");
	cam->mdev.dev = dev;
	media_device_init(&cam->mdev);
	cam->v4l2_dev.mdev = &cam->mdev;
	ret = v4l2_device_register(dev, &cam->v4l2_dev);
	if (ret)
		goto err_mdev;
	v4l2_async_nf_init(&cam->notifier, &cam->v4l2_dev);
	cam->notifier.ops = &cam_notify_ops;
	ret = cam_parse_dt(cam);
	if (ret)
		goto err_csi;

	q = &cam->queue;
	q->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	q->io_modes = VB2_MMAP | VB2_DMABUF;
	q->drv_priv = cam;
	q->buf_struct_size = sizeof(struct cam_buffer);
	q->ops = &cam_queue_ops;
	q->mem_ops = &vb2_dma_contig_memops;
	q->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
	q->min_queued_buffers = 1;
	q->lock = &cam->lock;
	q->dev = dev;
	ret = vb2_queue_init(q);
	if (ret)
		goto err_csi;

	cam->pix.width = CAM_DEF_WIDTH;
	cam->pix.height = CAM_DEF_HEIGHT;
	cam_adjust_format(&cam->pix);
	vdev = &cam->vdev;
	strscpy(vdev->name, "mt6993-capture");
	vdev->v4l2_dev = &cam->v4l2_dev;
	vdev->fops = &cam_fops;
	vdev->ioctl_ops = &cam_ioctl_ops;
	vdev->release = video_device_release_empty;
	vdev->lock = &cam->lock;
	vdev->queue = q;
	vdev->device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING | V4L2_CAP_IO_MC;
	vdev->entity.ops = &cam_vdev_entity_ops;
	video_set_drvdata(vdev, cam);
	cam->vdev_pad.flags = MEDIA_PAD_FL_SINK | MEDIA_PAD_FL_MUST_CONNECT;
	ret = media_entity_pads_init(&vdev->entity, 1, &cam->vdev_pad);
	if (ret)
		goto err_csi;
	ret = video_register_device(vdev, VFL_TYPE_VIDEO, -1);
	if (ret)
		goto err_csi;
	for (i = 0; i < CSI_PORTS; i++) {
		if (!cam->csis[i])
			continue;
		ret = media_create_pad_link(&cam->csis[i]->sd.entity, 1, &vdev->entity, 0, flags);
		if (ret)
			goto err_video;
		flags = 0;	/* the first one is on */
	}

	ret = v4l2_async_nf_register(&cam->notifier);
	if (ret)
		goto err_video;
	/* The focus motor of a sensor is added after cam_notify_bound(), so the last has no node. */
	ret = v4l2_device_register_subdev_nodes(&cam->v4l2_dev);
	if (ret)
		goto err_notifier;
	ret = media_device_register(&cam->mdev);
	if (ret)
		goto err_notifier;
	return 0;

err_notifier:
	v4l2_async_nf_unregister(&cam->notifier);
err_video:
	vb2_video_unregister_device(vdev);
err_csi:
	cam_csi_remove(cam);
	v4l2_async_nf_cleanup(&cam->notifier);
	v4l2_device_unregister(&cam->v4l2_dev);
err_mdev:
	media_device_cleanup(&cam->mdev);
	return ret;
}

static void cam_remove(struct platform_device *pdev)
{
	struct mt6993_cam *cam = platform_get_drvdata(pdev);

	media_device_unregister(&cam->mdev);
	v4l2_async_nf_unregister(&cam->notifier);
	v4l2_async_nf_cleanup(&cam->notifier);
	vb2_video_unregister_device(&cam->vdev);
	cam_csi_remove(cam);
	v4l2_device_unregister(&cam->v4l2_dev);
	media_device_cleanup(&cam->mdev);
	mutex_destroy(&cam->lock);
}

static const struct of_device_id cam_of_match[] = {
	{ .compatible = "mediatek,mt6993-camera" },
	{ }
};
MODULE_DEVICE_TABLE(of, cam_of_match);

static struct platform_driver cam_driver = {
	.probe = cam_probe,
	.remove = cam_remove,
	.driver = {
		.name = "mt6993-camera",
		.of_match_table = cam_of_match,
	},
};
module_platform_driver(cam_driver);

MODULE_DESCRIPTION("MediaTek MT6993 camera capture driver");
MODULE_LICENSE("GPL");
