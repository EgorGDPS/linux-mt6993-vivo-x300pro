// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vivo X300 Pro (PD2502 / MT6993) Stereo Speaker Audio Driver
 * AFE DL0 (audio-sram@1a120000) -> ETDM_IN4/OUT4 (GPIO 108..111) -> Dual AW88460 (I2C6 @ 0x34 & 0x35)
 */

#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/unaligned.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/spmi.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/uio.h>
#include <sound/control.h>
#include <sound/core.h>
#include <sound/initval.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/tlv.h>


#define DRV_NAME		"mt6993-spk-audio"

/* Hardware physical bases (MT6993) */
#define AFE_BASE_PHYS		0x1a110000ULL
#define AFE_BASE_SIZE		0x10000U
#define AUDIO_SRAM_PHYS		0x1a120000ULL
#define AUDIO_SRAM_SIZE		0x20000U	/* 128 KiB internal audio SRAM */
#define GPIO_BASE_PHYS		0x1002d000ULL
#define GPIO_BASE_SIZE		0x1000U
#define IIC_WRAP_S_PHYS		0x129d0000ULL
#define IIC_WRAP_S_SIZE		0x1000U
#define I2C6_BASE_PHYS		0x12990000ULL
#define I2C6_BASE_SIZE		0x1000U

/* AFE registers (IPM 2.0, verified against MT8196 & vendor snd-soc-mt6993-afe.ko) */
#define AUDIO_TOP_CON0		0x0000
#define AUDIO_TOP_CON1		0x0004
#define AUDIO_TOP_CON2		0x0008
#define AUDIO_TOP_CON3		0x000c
#define AUDIO_TOP_CON4		0x0010
#define AUDIO_ENGEN_CON0	0x0014
#define AFE_APLL2_TUNER_CFG	0x0038
#define AUD_TOP_CFG_VLP_RG	0x0098
#define ETDM_IN4_CON0		0x13c0
#define ETDM_IN4_CON1		0x13c4
#define ETDM_IN4_CON2		0x13c8
#define ETDM_IN4_CON3		0x13cc
#define ETDM_IN4_CON4		0x13d0
#define ETDM_OUT4_CON0		0x1580
#define ETDM_OUT4_CON1		0x1584
#define ETDM_OUT4_CON2		0x1588
#define ETDM_OUT4_CON4		0x1590
#define ETDM_4_7_COWORK_CON0	0x1690
#define AFE_CONN116_1		0x2f04
#define AFE_CONN117_1		0x2f24
#define AFE_DL0_BASE_MSB	0x4440
#define AFE_DL0_BASE		0x4444
#define AFE_DL0_CUR_MSB		0x4448
#define AFE_DL0_CUR		0x444c
#define AFE_DL0_END_MSB		0x4450
#define AFE_DL0_END		0x4454
#define AFE_DL0_CON0		0x4460

/* Dual AW88460 (PID 0x2308) on I2C6 */
#define AW88460_ADDR_TOP	0x34	/* top/left speaker (reset GPIO 134) */
#define AW88460_ADDR_BOT	0x35	/* bottom/right speaker (reset GPIO 35) */
#define AW88460_REG_ID		0x00
#define AW88460_REG_SYSST	0x01
#define AW88460_REG_SYSCTRL	0x04
#define AW88460_REG_SYSCTRL2	0x05
#define AW88460_SYSCTRL_ON	0xf240	/* Vivo Music profile active + I2SEN=1 */
#define AW88460_SYSCTRL_RCV	0xf2c0	/* same, receiver mode */
#define AW88460_SYSCTRL_OFF	0xc303	/* PWDN | AMPPD | HMUTE | ULS_HMUTE */

/*
 * Tuning of the two amplifiers. It belongs to vivo and is read from the file on the phone's
 * own stock system (scripts/extract-firmware.sh). Without it the amplifiers stay off:
 * their power-on defaults aren't meant for these speakers.
 */
#define AW88460_ACF		"vivo/aw88460_acf_PD2502F_EX.bin"
#define AW88460_MAX_REGS	80

struct aw_profile {
	int n;
	struct { u8 reg; u16 val; } r[AW88460_MAX_REGS];
};

struct mt6993_spk {
	struct platform_device *pdev;
	struct snd_card *card;
	struct snd_pcm *pcm;
	struct snd_pcm_substream *substream;

	void __iomem *afe;
	void __iomem *sram;
	void __iomem *gpio;
	void __iomem *iic_wrap;
	void __iomem *i2c6;

	struct hrtimer timer;
	spinlock_t lock;
	struct mutex i2c_lock;
	bool running;
	u32 period_bytes;
	u32 buf_bytes;
	u32 last_pos;
	u32 elapsed_acc;

	int volume;	/* 0..64 (64 = -4 dB max safe, 0 = mute) */
	bool unmuted;
	u16 aw_id[2];
	struct aw_profile music[2], receiver;	/* top, bottom; top */
	bool tuned;

	/* capture */
	struct snd_pcm_substream *mic_ss;
	struct spmi_device *mic_pmic;
	struct hrtimer mic_timer;
	bool mic_powered;
	bool mic_running;
	bool mic_started;	/* past MIC_LAG */
	u32 mic_period;
	u32 mic_buf;
	u32 mic_last;
	u32 mic_acc;
	int mic_gain;	/* 0..MIC_GAIN_MAX, 6 dB steps */
	int mic_src;

	/* phone call */
	struct mutex voice_lock;
	int voice;		/* VOICE_* */
	bool voice_mic_off;
	int voice_boost;	/* 0..VOICE_BOOST_MAX, 6 dB steps */
	int voice_spk_extra;	/* 0..VOICE_EXTRA_MAX dB, speaker mode only */
	bool rcv_profile;	/* top amplifier holds the receiver profile */
};

enum { VOICE_OFF, VOICE_EARPIECE, VOICE_SPEAKER };
#define VOICE_BOOST_MAX	4
#define VOICE_EXTRA_MAX	12
#define MIC_GAIN_MAX	7

/*
 * Microphones: three digital mics on the AP DMIC inputs, 48 kHz.
 * Uplink n (0..2) is ADDA_UL_CH(2n+1)/CH(2n+2).
 */
#define PLAY_SRAM_SIZE		0x16000U	/* playback: first 88 KiB */
						/* then 8 KiB Bluetooth voice */
#define MIC_SRAM_OFS		0x18000U	/* capture: last 32 KiB */
#define MIC_SRAM_SIZE		0x8000U
#define AFE_ADDA_UL_CON0(n)	(0x0bd0 + (n) * 0x80)
#define AFE_ADDA_UL_CON1(n)	(0x0bd4 + (n) * 0x80)
#define AFE_ADDA_UL_IIR(n)	(0x0bec + (n) * 0x80)
#define AFE_SOUNDWIRE_PDI(n)	(0xb008 + (n) * 4)	/* PDI2..4 */
#define AFE_MTKAIFV4_RX_CFG0	0x1288
#define AFE_CONN018_0		0x22c0		/* -> VUL0 left */
#define AFE_CONN019_0		0x22e0		/* -> VUL0 right */
#define AFE_VUL0_BASE_MSB	0x4d60
#define AFE_VUL0_BASE		0x4d64
#define AFE_VUL0_CUR		0x4d6c
#define AFE_VUL0_END_MSB	0x4d70
#define AFE_VUL0_END		0x4d74
#define AFE_VUL0_CON0		0x4d80
#define VUL0_ON			BIT(28)

static const struct { u8 pin, mode; } mic_pins[] = {	/* clock, data */
	{ 180, 1 }, { 181, 1 }, { 12, 1 }, { 13, 1 }, { 222, 4 }, { 223, 4 },
};
static const char * const mic_names[] = { "Main", "Back", "Third", "Main and Back", "Call" };
/* interconnect inputs for left and right: CH3 = main, CH1 = back, CH5 = third */
static const u8 mic_route[][2] = { { 18, 18 }, { 16, 16 }, { 24, 24 }, { 18, 16 }, { 0, 0 } };
#define MIC_SRC_CALL	4	/* what the other side says, for tests */

static const u8 aw_addrs[2] = { AW88460_ADDR_TOP, AW88460_ADDR_BOT };
static struct platform_device *mt6993_spk_pdev;

/* MT6993 pinctrl: 4 pins per 32-bit MODE reg (5 bits each, byte-spaced) */
static void mt6993_gpio_set_mode(struct mt6993_spk *spk, u32 pin, u32 mode)
{
	u32 reg = 0x300 + (pin / 4) * 0x10;
	u32 sh = (pin % 4) * 8;

	writel(0x1fU << sh, spk->gpio + reg + 8);
	if (mode)
		writel((mode & 0x1fU) << sh, spk->gpio + reg + 4);
}

static void mt6993_gpio_set_out(struct mt6993_spk *spk, u32 pin, int val)
{
	u32 dir_reg = 0x000 + (pin / 32) * 0x10;
	u32 dout_reg = 0x100 + (pin / 32) * 0x10;
	u32 bit = BIT(pin % 32);

	mt6993_gpio_set_mode(spk, pin, 0);
	writel(bit, spk->gpio + dir_reg + 4);
	writel(bit, spk->gpio + dout_reg + (val ? 4 : 8));
}

static void mt6993_i2c6_init_hw(struct mt6993_spk *spk)
{
	writel(0x1f, spk->iic_wrap + 0xe04);
	mt6993_gpio_set_mode(spk, 114, 1); /* SCL6 */
	mt6993_gpio_set_mode(spk, 115, 1); /* SDA6 */
}

static int mt6993_i2c6_xfer(struct mt6993_spk *spk, u8 addr, bool read,
			    u8 *buf, int len)
{
	int i, timeout;
	u32 st = 0;

	writel(1, spk->i2c6 + 0x50);
	udelay(50);
	writel(1, spk->i2c6 + 0x38);
	writel(0x3ff, spk->i2c6 + 0x0c);
	writel(0x0001, spk->i2c6 + 0x48);
	writel(0x0520, spk->i2c6 + 0x20);
	writel(0x0520, spk->i2c6 + 0x2c);
	writel(0x0003, spk->i2c6 + 0x34);
	writel((addr << 1) | (read ? 1 : 0), spk->i2c6 + 0x94);
	writel(0x0020, spk->i2c6 + 0x10);
	writel(len, spk->i2c6 + 0x14);
	writel(1, spk->i2c6 + 0x18);

	if (!read) {
		for (i = 0; i < len; i++)
			writeb(buf[i], spk->i2c6 + 0x00);
	}

	writel(1, spk->i2c6 + 0x24);
	for (timeout = 0; timeout < 2000; timeout++) {
		st = readl(spk->i2c6 + 0x0c);
		if (st)
			break;
		udelay(20);
	}

	if (read && st == 1) {
		for (i = 0; i < len; i++)
			buf[i] = readb(spk->i2c6 + 0x00);
	}
	writel(st, spk->i2c6 + 0x0c);

	return (st == 1) ? 0 : -EIO;
}

static int aw88460_read16(struct mt6993_spk *spk, u8 addr, u8 reg, u16 *val)
{
	u8 buf[2] = { 0, 0 };
	int ret;

	ret = mt6993_i2c6_xfer(spk, addr, false, &reg, 1);
	if (ret)
		return ret;
	ret = mt6993_i2c6_xfer(spk, addr, true, buf, 2);
	if (ret)
		return ret;
	*val = ((u16)buf[0] << 8) | buf[1];
	return 0;
}

static int aw88460_write16(struct mt6993_spk *spk, u8 addr, u8 reg, u16 val)
{
	u8 buf[3] = { reg, (val >> 8) & 0xff, val & 0xff };

	return mt6993_i2c6_xfer(spk, addr, false, buf, 3);
}

/*
 * AW88460 (PID 0x2308) SYSCTRL2 (0x05) bits [9:0]:
 * 0x000 = 0 dB (max), 0.125 dB per step (0x020 = -4 dB, 0x100 = -32 dB, 0x3ff = mute).
 */
static void aw88460_apply_volume_locked(struct mt6993_spk *spk)
{
	int v = clamp(spk->volume, 0, 64);
	u16 atten = (v == 0) ? 0x3ffU : (u16)(0x020U + (64 - v) * 8U); /* -4 dB .. -68 dB */
	int i;

	for (i = 0; i < 2; i++) {
		u16 val = 0;

		if (!spk->aw_id[i])
			continue;
		if (aw88460_read16(spk, aw_addrs[i], AW88460_REG_SYSCTRL2, &val))
			continue;
		val = (val & 0xfc00U) | (atten & 0x03ffU);
		aw88460_write16(spk, aw_addrs[i], AW88460_REG_SYSCTRL2, val);
	}
}

/*
 * The file: "PD2502" header, then 0x60 byte entries from 0x7c on that start with the profile
 * name and point to register blocks. An entry's own fields sit just before its name.
 */
#define ACF_NAMES	0x7c
#define ACF_ENTRY	0x60
#define ACF_REG_LIST	4		/* block type: register list */

static bool acf_profile(const struct firmware *fw, const char *name, unsigned int amp,
			struct aw_profile *p, u32 skip)
{
	const u8 *d = fw->data, *b;
	u32 at, off, len, sum, n, i;

	for (at = ACF_NAMES; at + ACF_ENTRY <= fw->size; at += ACF_ENTRY) {
		if (strncmp(d + at, name, 16) || get_unaligned_le16(d + at - 0x18) != amp ||
		    get_unaligned_le32(d + at - 0x10) != ACF_REG_LIST)
			continue;
		len = get_unaligned_le32(d + at - 0x0c);
		off = get_unaligned_le32(d + at - 0x08);
		if (len < 0x40 || off > fw->size || len > fw->size - off)
			return false;
		b = d + off;
		for (sum = 0, i = 4; i < len; i++)
			sum += b[i];
		n = get_unaligned_le32(b + 0x3c);
		if (sum != get_unaligned_le32(b) || n > (len - 0x40) / 4 || n > AW88460_MAX_REGS)
			return false;
		for (p->n = 0, i = 0; i < n; i++) {
			u16 reg = get_unaligned_le16(b + 0x40 + i * 4);

			if (reg > 0xff)
				return false;
			/* the driver switches the amplifier itself */
			if (reg == AW88460_REG_SYSCTRL || (skip && (reg == 0x03 || reg == 0xff)))
				continue;
			p->r[p->n].reg = reg;
			p->r[p->n++].val = get_unaligned_le16(b + 0x42 + i * 4);
		}
		return p->n > 0;
	}
	return false;
}

static void aw88460_read_tuning(struct mt6993_spk *spk)
{
	struct device *dev = &spk->pdev->dev;
	const struct firmware *fw;

	if (request_firmware(&fw, AW88460_ACF, dev)) {
		dev_warn(dev, "no speaker tuning (%s): speakers and earpiece stay off\n",
			 AW88460_ACF);
		return;
	}
	spk->tuned = acf_profile(fw, "Music", 0, &spk->music[0], 0) &&
		     acf_profile(fw, "Music", 1, &spk->music[1], 0) &&
		     acf_profile(fw, "Receiver", 0, &spk->receiver, 1);
	release_firmware(fw);
	if (!spk->tuned)
		dev_err(dev, "%s isn't usable: speakers and earpiece stay off\n", AW88460_ACF);
}

static void aw88460_write_profile(struct mt6993_spk *spk, u8 addr, const struct aw_profile *p)
{
	int i;

	for (i = 0; i < p->n; i++)
		aw88460_write16(spk, addr, p->r[i].reg, p->r[i].val);
}

static void aw88460_load_profile_locked(struct mt6993_spk *spk)
{
	int i;

	for (i = 0; i < 2; i++)
		if (spk->aw_id[i])
			aw88460_write_profile(spk, aw_addrs[i], &spk->music[i]);
	aw88460_apply_volume_locked(spk);
}

static void aw88460_top_profile_locked(struct mt6993_spk *spk, bool rcv)
{
	if (!spk->aw_id[0] || !spk->tuned || spk->rcv_profile == rcv)
		return;
	aw88460_write16(spk, AW88460_ADDR_TOP, AW88460_REG_SYSCTRL, AW88460_SYSCTRL_OFF);
	aw88460_write_profile(spk, AW88460_ADDR_TOP, rcv ? &spk->receiver : &spk->music[0]);
	spk->rcv_profile = rcv;
}

static void aw88460_power(struct mt6993_spk *spk, bool on)
{
	bool rcv;
	int i;

	mutex_lock(&spk->i2c_lock);
	mt6993_i2c6_init_hw(spk);
	/* a call keeps the amplifiers on, whatever playback does */
	rcv = spk->voice == VOICE_EARPIECE;
	aw88460_top_profile_locked(spk, rcv);

	if (spk->tuned && (spk->voice || (on && spk->unmuted))) {
		aw88460_apply_volume_locked(spk);
		for (i = 0; i < 2; i++) {
			u16 v = !rcv ? AW88460_SYSCTRL_ON :
				i == 0 ? AW88460_SYSCTRL_RCV : AW88460_SYSCTRL_OFF;

			if (spk->aw_id[i])
				aw88460_write16(spk, aw_addrs[i], AW88460_REG_SYSCTRL, v);
		}
	} else {
		for (i = 0; i < 2; i++) {
			if (spk->aw_id[i])
				aw88460_write16(spk, aw_addrs[i], AW88460_REG_SYSCTRL,
						AW88460_SYSCTRL_OFF);
		}
	}
	mutex_unlock(&spk->i2c_lock);
}

static void mt6993_i2s_start(struct mt6993_spk *spk)
{
	u32 val;

	/* Mux GPIO 108..111 to mode 5 (I2S4 / ETDM4) */
	mt6993_gpio_set_mode(spk, 108, 5);
	mt6993_gpio_set_mode(spk, 109, 5);
	mt6993_gpio_set_mode(spk, 110, 5);
	mt6993_gpio_set_mode(spk, 111, 5);

	/* Unmask all AFE top clocks (CON0..CON4), enable APLL2 tuner & 48 kHz engine */
	writel(0, spk->afe + AUDIO_TOP_CON0);
	writel(0, spk->afe + AUDIO_TOP_CON1);
	writel(0, spk->afe + AUDIO_TOP_CON2);
	writel(0, spk->afe + AUDIO_TOP_CON3);
	writel(0, spk->afe + AUDIO_TOP_CON4);
	writel(0x375, spk->afe + AFE_APLL2_TUNER_CFG);
	val = readl(spk->afe + AUDIO_ENGEN_CON0);
	val |= BIT(3) | BIT(1) | BIT(0);
	writel(val, spk->afe + AUDIO_ENGEN_CON0);

	/* Enable I2S4 pad-top clock output (RG_I2S4_PAD_TOP_CK_EN = BIT(5)) */
	val = readl(spk->afe + AUD_TOP_CFG_VLP_RG);
	val &= ~(BIT(20) | BIT(21));
	val |= BIT(5);
	writel(val, spk->afe + AUD_TOP_CFG_VLP_RG);

	/*
	 * ETDM_IN4 master (50/50 64fs 32-bit slots on GPIO 108 BCK / 109 LRCK)
	 * + ETDM_OUT4 slave+sync (GPIO 111 SDATA) with OUT4_DATA_SEL = 8.
	 * Preserve MT6993 hardware reset defaults (CK_EN_SEL_AUTO, SHIFT_AUTO,
	 * LRCK_AUTO_MODE, MASK_AUTO, REDUNDANT_0) so ETDM_OUT4 shifts cleanly.
	 */
	writel(8U, spk->afe + ETDM_4_7_COWORK_CON0);

	writel(0x01f09065U, spk->afe + ETDM_IN4_CON1);
	writel(0x44044400U, spk->afe + ETDM_IN4_CON2);
	writel((5U << 26) | 6U, spk->afe + ETDM_IN4_CON3);
	writel((0xaU << 20), spk->afe + ETDM_IN4_CON4);
	writel(0x109ff801U, spk->afe + ETDM_IN4_CON0);

	writel(0x200184c5U, spk->afe + ETDM_OUT4_CON1);
	writel(0x04f00406U, spk->afe + ETDM_OUT4_CON2);
	writel(0x76543210U, spk->afe + 0x158c);
	writel(0x0a000445U, spk->afe + ETDM_OUT4_CON4);
	writel(0x00000000U, spk->afe + 0x1594);
	writel(0x109ff823U, spk->afe + ETDM_OUT4_CON0);
}

static void mt6993_i2s_stop(struct mt6993_spk *spk)
{
	writel(readl(spk->afe + ETDM_OUT4_CON0) & ~BIT(0), spk->afe + ETDM_OUT4_CON0);
	writel(readl(spk->afe + ETDM_IN4_CON0) & ~BIT(0), spk->afe + ETDM_IN4_CON0);
}

static void mt6993_afe_start_hw(struct mt6993_spk *spk)
{
	/* a call has it running already */
	if (!spk->voice)
		mt6993_i2s_start(spk);

	/* Route DL0_CH1 -> I2SOUT4_CH1, DL0_CH2 -> I2SOUT4_CH2 */
	writel(readl(spk->afe + AFE_CONN116_1) | BIT(0), spk->afe + AFE_CONN116_1);
	writel(readl(spk->afe + AFE_CONN117_1) | BIT(1), spk->afe + AFE_CONN117_1);

	/* Configure AFE DL0 DMA ring buffer in audio-sram@1a120000 */
	writel(0, spk->afe + AFE_DL0_BASE_MSB);
	writel((u32)AUDIO_SRAM_PHYS, spk->afe + AFE_DL0_BASE);
	writel(0, spk->afe + AFE_DL0_END_MSB);
	writel((u32)(AUDIO_SRAM_PHYS + spk->buf_bytes - 1), spk->afe + AFE_DL0_END);
	/* DL0_CON0: NORMAL_MODE(bit3) + MINLEN/MAXLEN(0x33) + PBUF(3) + 48k(0xa) + ON(bit28) */
	writel(0x10330a68U, spk->afe + AFE_DL0_CON0);
}

static void mt6993_afe_stop_hw(struct mt6993_spk *spk)
{
	writel(0x00330a68U, spk->afe + AFE_DL0_CON0);
	if (!spk->voice)
		mt6993_i2s_stop(spk);
}

static enum hrtimer_restart mt6993_spk_timer(struct hrtimer *t)
{
	struct mt6993_spk *spk = container_of(t, struct mt6993_spk, timer);
	struct snd_pcm_substream *ss;
	u32 cur, pos, delta;
	bool elapsed = false;
	unsigned long flags;

	spin_lock_irqsave(&spk->lock, flags);
	if (!spk->running || !spk->substream) {
		spin_unlock_irqrestore(&spk->lock, flags);
		return HRTIMER_NORESTART;
	}
	ss = spk->substream;

	cur = readl(spk->afe + AFE_DL0_CUR);
	if (cur >= (u32)AUDIO_SRAM_PHYS && cur < (u32)AUDIO_SRAM_PHYS + spk->buf_bytes)
		pos = cur - (u32)AUDIO_SRAM_PHYS;
	else
		pos = spk->last_pos;

	delta = (pos >= spk->last_pos) ? (pos - spk->last_pos) :
					 (spk->buf_bytes - spk->last_pos + pos);
	spk->last_pos = pos;
	spk->elapsed_acc += delta;
	if (spk->elapsed_acc >= spk->period_bytes) {
		spk->elapsed_acc %= spk->period_bytes;
		elapsed = true;
	}
	spin_unlock_irqrestore(&spk->lock, flags);

	if (elapsed)
		snd_pcm_period_elapsed(ss);

	hrtimer_forward_now(t, ms_to_ktime(2));
	return HRTIMER_RESTART;
}

static const struct snd_pcm_hardware mt6993_spk_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = PLAY_SRAM_SIZE,
	.period_bytes_min = 1024,
	.period_bytes_max = 16 * 1024,
	.periods_min = 2,
	.periods_max = 32,
};

static int mt6993_pcm_open(struct snd_pcm_substream *ss)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	int ret;

	ss->runtime->hw = mt6993_spk_hw;
	/* AFE_DL0_END ignores bits [3:0] (16-byte burst aligned) */
	ret = snd_pcm_hw_constraint_step(ss->runtime, 0,
					 SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 16);
	if (ret < 0)
		return ret;
	ret = snd_pcm_hw_constraint_step(ss->runtime, 0,
					 SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 16);
	if (ret < 0)
		return ret;
	spk->substream = ss;
	return 0;
}

static int mt6993_pcm_close(struct snd_pcm_substream *ss)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);

	aw88460_power(spk, false);
	spk->substream = NULL;
	return 0;
}

static int mt6993_pcm_hw_params(struct snd_pcm_substream *ss,
				struct snd_pcm_hw_params *params)
{
	return 0;
}

static int mt6993_pcm_prepare(struct snd_pcm_substream *ss)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);

	spk->buf_bytes = min_t(u32, snd_pcm_lib_buffer_bytes(ss), PLAY_SRAM_SIZE);
	spk->period_bytes = snd_pcm_lib_period_bytes(ss);
	spk->last_pos = 0;
	spk->elapsed_acc = 0;
	memset_io(spk->sram, 0, spk->buf_bytes);
	wmb();
	aw88460_power(spk, true);
	return 0;
}

static int mt6993_pcm_copy(struct snd_pcm_substream *ss, int channel,
			   unsigned long pos, struct iov_iter *iter,
			   unsigned long bytes)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	u8 bounce[1024];

	if (pos + bytes > PLAY_SRAM_SIZE)
		return -EINVAL;

	while (bytes) {
		size_t chunk = min_t(size_t, bytes, sizeof(bounce));

		if (copy_from_iter(bounce, chunk, iter) != chunk)
			return -EFAULT;
		memcpy_toio(spk->sram + pos, bounce, chunk);
		pos += chunk;
		bytes -= chunk;
	}
	wmb();
	return 0;
}

static int mt6993_pcm_fill_silence(struct snd_pcm_substream *ss, int channel,
				   unsigned long pos, unsigned long count)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);

	if (pos + count > PLAY_SRAM_SIZE)
		return -EINVAL;
	memset_io(spk->sram + pos, 0, count);
	wmb();
	return 0;
}

static int mt6993_pcm_trigger(struct snd_pcm_substream *ss, int cmd)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	unsigned long flags;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
		spin_lock_irqsave(&spk->lock, flags);
		spk->running = true;
		spk->last_pos = 0;
		spk->elapsed_acc = 0;
		mt6993_afe_start_hw(spk);
		hrtimer_start(&spk->timer, ms_to_ktime(2), HRTIMER_MODE_REL);
		spin_unlock_irqrestore(&spk->lock, flags);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		spin_lock_irqsave(&spk->lock, flags);
		spk->running = false;
		mt6993_afe_stop_hw(spk);
		spin_unlock_irqrestore(&spk->lock, flags);
		hrtimer_try_to_cancel(&spk->timer);
		return 0;
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t mt6993_pcm_pointer(struct snd_pcm_substream *ss)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	u32 cur = readl(spk->afe + AFE_DL0_CUR);
	u32 pos;

	if (cur >= (u32)AUDIO_SRAM_PHYS && cur < (u32)AUDIO_SRAM_PHYS + spk->buf_bytes)
		pos = cur - (u32)AUDIO_SRAM_PHYS;
	else
		pos = spk->last_pos;

	return bytes_to_frames(ss->runtime, pos);
}

static const struct snd_pcm_ops mt6993_pcm_ops = {
	.open = mt6993_pcm_open,
	.close = mt6993_pcm_close,
	.hw_params = mt6993_pcm_hw_params,
	.prepare = mt6993_pcm_prepare,
	.trigger = mt6993_pcm_trigger,
	.pointer = mt6993_pcm_pointer,
	.copy = mt6993_pcm_copy,
	.fill_silence = mt6993_pcm_fill_silence,
};

static const DECLARE_TLV_DB_SCALE(mt6993_vol_tlv, -6800, 100, 1);

static int mt6993_vol_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *uinfo)
{
	uinfo->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	uinfo->count = 1;
	uinfo->value.integer.min = 0;
	uinfo->value.integer.max = 64;
	return 0;
}

static int mt6993_vol_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uval)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(kc);

	uval->value.integer.value[0] = spk->volume;
	return 0;
}

static int mt6993_vol_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uval)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(kc);
	int v = clamp_t(int, uval->value.integer.value[0], 0, 64);

	if (spk->volume == v)
		return 0;
	spk->volume = v;
	mutex_lock(&spk->i2c_lock);
	aw88460_apply_volume_locked(spk);
	mutex_unlock(&spk->i2c_lock);
	return 1;
}

static int mt6993_mute_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *uinfo)
{
	uinfo->type = SNDRV_CTL_ELEM_TYPE_BOOLEAN;
	uinfo->count = 1;
	uinfo->value.integer.min = 0;
	uinfo->value.integer.max = 1;
	return 0;
}

static int mt6993_mute_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uval)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(kc);

	uval->value.integer.value[0] = spk->unmuted ? 1 : 0;
	return 0;
}

static int mt6993_mute_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uval)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(kc);
	bool unmuted = !!uval->value.integer.value[0];

	if (spk->unmuted == unmuted)
		return 0;
	spk->unmuted = unmuted;
	aw88460_power(spk, spk->running && unmuted);
	return 1;
}

static const struct snd_kcontrol_new mt6993_ctls[] = {
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Master Playback Volume",
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.tlv.p = mt6993_vol_tlv,
		.info = mt6993_vol_info,
		.get = mt6993_vol_get,
		.put = mt6993_vol_put,
	},
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Master Playback Switch",
		.info = mt6993_mute_info,
		.get = mt6993_mute_get,
		.put = mt6993_mute_put,
	},
};

/* ---- microphones ---- */

static void afe_rmw(struct mt6993_spk *spk, u32 reg, u32 mask, u32 val)
{
	writel((readl(spk->afe + reg) & ~mask) | val, spk->afe + reg);
}

/*
 * MT6661 #6 LDC0_3 feeds the mics. Its preset is 2.8 V, the mics and their inputs
 * are 1.8 V parts, so set the voltage first and only then switch it on.
 */
static int mic_rail(struct mt6993_spk *spk, bool on)
{
	struct spmi_device *p = spk->mic_pmic;
	u8 en, v = 0x02;		/* 1.8 V, no trim */
	int ret;

	if (!p)
		return -ENODEV;
	ret = spmi_ext_register_readl(p, 0x1f07, &en, 1);
	if (ret)
		return ret;
	if (on) {
		ret = spmi_ext_register_writel(p, 0x1e61, &v, 1);
		v = 0xff;
		if (!ret)
			ret = spmi_ext_register_readl(p, 0x1e61, &v, 1);
		if (ret || v != 0x02) {
			dev_err(&spk->pdev->dev, "mic supply not at 1.8 V (%d, 0x%x)\n", ret, v);
			return ret ?: -EIO;
		}
	}
	en = on ? en | BIT(0) : en & ~BIT(0);
	return spmi_ext_register_writel(p, 0x1f07, &en, 1);
}

static struct spmi_device *mic_find_pmic(void)
{
	struct device_node *np;
	struct spmi_device *p4 = NULL, *p6;
	u32 reg;

	/* #6 is not in the device tree; it shares the bus with #4 */
	for_each_compatible_node(np, NULL, "mediatek,mt6661") {
		if (!of_property_read_u32(np, "reg", &reg) && reg == 4) {
			p4 = spmi_find_device_by_of_node(np);
			of_node_put(np);
			break;
		}
	}
	if (!p4)
		return NULL;
	p6 = spmi_device_alloc(p4->ctrl);
	put_device(&p4->dev);
	if (p6)
		p6->usid = 6;
	return p6;
}

static int mic_power(struct mt6993_spk *spk, bool on)
{
	unsigned long flags;
	int i, ret;

	if (on == spk->mic_powered)
		return 0;
	if (on) {
		ret = mic_rail(spk, true);
		if (ret)
			return ret;
	}
	spin_lock_irqsave(&spk->lock, flags);
	if (on) {
		for (i = 0; i < 5; i++)
			writel(0, spk->afe + AUDIO_TOP_CON0 + i * 4);
		afe_rmw(spk, AUDIO_ENGEN_CON0, 0, BIT(3) | BIT(1) | BIT(0));
		for (i = 0; i < ARRAY_SIZE(mic_pins); i++)
			mt6993_gpio_set_mode(spk, mic_pins[i].pin, mic_pins[i].mode);
		afe_rmw(spk, AFE_MTKAIFV4_RX_CFG0, BIT(16) | BIT(17) | BIT(18), 0);
	}
	for (i = 0; i < 3; i++) {
		if (!on) {
			afe_rmw(spk, AFE_ADDA_UL_CON0(i), BIT(0), 0);
			afe_rmw(spk, AFE_ADDA_UL_CON0(i), BIT(16), 0);
			continue;
		}
		afe_rmw(spk, AFE_SOUNDWIRE_PDI(i), 0, BIT(10));	/* not from SoundWire */
		/* 35 Hz high-pass */
		writel(0x00000000, spk->afe + AFE_ADDA_UL_IIR(i));
		writel(0x00003fb8, spk->afe + AFE_ADDA_UL_IIR(i) + 0x4);
		writel(0x3fb80000, spk->afe + AFE_ADDA_UL_IIR(i) + 0x8);
		writel(0x3fb80000, spk->afe + AFE_ADDA_UL_IIR(i) + 0xc);
		writel(0x0000c048, spk->afe + AFE_ADDA_UL_IIR(i) + 0x10);
		/* 48 kHz, 3.25 MHz bit clock, both channels, clock phases 0 and 4 */
		afe_rmw(spk, AFE_ADDA_UL_CON0(i),
			(7 << 27) | (7 << 24) | (7 << 17) | (3 << 14) | (7 << 7) | BIT(5),
			(4 << 24) | BIT(22) | BIT(21) | (3 << 17) | BIT(10) | BIT(1));
		afe_rmw(spk, AFE_ADDA_UL_CON1(i), 0xffff0000 | (7 << 12) | BIT(4) | 3,
			(0x7fff << 16) | 2);
		afe_rmw(spk, AFE_ADDA_UL_CON0(i), 0, BIT(16));	/* mic clock on */
		afe_rmw(spk, AFE_ADDA_UL_CON0(i), 0, BIT(0));
	}
	if (!on)
		for (i = 0; i < ARRAY_SIZE(mic_pins); i += 2)
			mt6993_gpio_set_mode(spk, mic_pins[i].pin, 0);
	spk->mic_powered = on;
	spin_unlock_irqrestore(&spk->lock, flags);
	if (on)
		msleep(60);		/* mics and filter settle */
	else
		mic_rail(spk, false);
	return 0;
}

/*
 * The hardware position runs ahead of what has landed in memory, so stay a little
 * behind it: readers that go right up to the position would get stale samples.
 */
#define MIC_LAG		256U		/* bytes, 0.7 ms */

static u32 mic_pos(struct mt6993_spk *spk)
{
	u32 cur = readl(spk->afe + AFE_VUL0_CUR) - (u32)(AUDIO_SRAM_PHYS + MIC_SRAM_OFS);

	if (cur >= spk->mic_buf)
		return spk->mic_last;
	if (cur >= MIC_LAG)
		spk->mic_started = true;
	else if (!spk->mic_started)
		return 0;
	return (cur + spk->mic_buf - MIC_LAG) % spk->mic_buf;
}

static enum hrtimer_restart mic_timer_fn(struct hrtimer *t)
{
	struct mt6993_spk *spk = container_of(t, struct mt6993_spk, mic_timer);
	bool elapsed = false;
	unsigned long flags;
	u32 pos;

	spin_lock_irqsave(&spk->lock, flags);
	if (!spk->mic_running) {
		spin_unlock_irqrestore(&spk->lock, flags);
		return HRTIMER_NORESTART;
	}
	pos = mic_pos(spk);
	spk->mic_acc += pos >= spk->mic_last ? pos - spk->mic_last :
					       spk->mic_buf - spk->mic_last + pos;
	spk->mic_last = pos;
	if (spk->mic_acc >= spk->mic_period) {
		spk->mic_acc %= spk->mic_period;
		elapsed = true;
	}
	spin_unlock_irqrestore(&spk->lock, flags);
	if (elapsed)
		snd_pcm_period_elapsed(spk->mic_ss);
	hrtimer_forward_now(t, ms_to_ktime(2));
	return HRTIMER_RESTART;
}

static const struct snd_pcm_hardware mic_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = SNDRV_PCM_FMTBIT_S32_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = MIC_SRAM_SIZE,
	.period_bytes_min = 1024,
	.period_bytes_max = MIC_SRAM_SIZE / 2,
	.periods_min = 2,
	.periods_max = 32,
};

static int mic_open(struct snd_pcm_substream *ss)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	int ret;

	if (!spk->mic_pmic)
		return -ENODEV;
	ss->runtime->hw = mic_hw;
	ret = snd_pcm_hw_constraint_step(ss->runtime, 0, SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 16);
	if (ret >= 0)
		ret = snd_pcm_hw_constraint_step(ss->runtime, 0,
						 SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 16);
	if (ret < 0)
		return ret;
	spk->mic_ss = ss;
	return 0;
}

static int mic_close(struct snd_pcm_substream *ss)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);

	hrtimer_cancel(&spk->mic_timer);
	mutex_lock(&spk->voice_lock);
	spk->mic_ss = NULL;
	if (!spk->voice)
		mic_power(spk, false);
	mutex_unlock(&spk->voice_lock);
	return 0;
}

static int mic_prepare(struct snd_pcm_substream *ss)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	int ret;

	hrtimer_cancel(&spk->mic_timer);
	spk->mic_buf = snd_pcm_lib_buffer_bytes(ss);
	spk->mic_period = snd_pcm_lib_period_bytes(ss);
	spk->mic_last = 0;
	spk->mic_acc = 0;
	memset_io(spk->sram + MIC_SRAM_OFS, 0, spk->mic_buf);
	mutex_lock(&spk->voice_lock);
	ret = mic_power(spk, true);
	mutex_unlock(&spk->voice_lock);
	return ret;
}

static int mic_trigger(struct snd_pcm_substream *ss, int cmd)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	u32 base = (u32)AUDIO_SRAM_PHYS + MIC_SRAM_OFS;
	unsigned long flags;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		spin_lock_irqsave(&spk->lock, flags);
		if (spk->mic_src == MIC_SRC_CALL) {
			writel(BIT(4), spk->afe + AFE_CONN018_0 + 0x10);
			writel(BIT(4), spk->afe + AFE_CONN019_0 + 0x10);
		} else {
			writel(BIT(mic_route[spk->mic_src][0]), spk->afe + AFE_CONN018_0);
			writel(BIT(mic_route[spk->mic_src][1]), spk->afe + AFE_CONN019_0);
		}
		writel(0, spk->afe + AFE_VUL0_BASE_MSB);
		writel(base, spk->afe + AFE_VUL0_BASE);
		writel(0, spk->afe + AFE_VUL0_END_MSB);
		writel(base + spk->mic_buf - 1, spk->afe + AFE_VUL0_END);
		/* 48 kHz stereo, 32-bit words */
		afe_rmw(spk, AFE_VUL0_CON0, VUL0_ON | (0x1f << 8) | BIT(5) | BIT(4) | 7,
			(0xa << 8) | 2);
		afe_rmw(spk, AFE_VUL0_CON0, 0, VUL0_ON);
		spk->mic_last = 0;
		spk->mic_acc = 0;
		spk->mic_started = false;
		spk->mic_running = true;
		hrtimer_start(&spk->mic_timer, ms_to_ktime(2), HRTIMER_MODE_REL);
		spin_unlock_irqrestore(&spk->lock, flags);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
		spin_lock_irqsave(&spk->lock, flags);
		spk->mic_running = false;
		afe_rmw(spk, AFE_VUL0_CON0, VUL0_ON, 0);
		writel(0, spk->afe + AFE_CONN018_0);
		writel(0, spk->afe + AFE_CONN019_0);
		writel(0, spk->afe + AFE_CONN018_0 + 0x10);
		writel(0, spk->afe + AFE_CONN019_0 + 0x10);
		spin_unlock_irqrestore(&spk->lock, flags);
		return 0;
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t mic_pointer(struct snd_pcm_substream *ss)
{
	return bytes_to_frames(ss->runtime, mic_pos(snd_pcm_substream_chip(ss)));
}

/* The mics are quiet, about -26 dBFS at 94 dB SPL: apply the gain on the way out. */
static int mic_copy(struct snd_pcm_substream *ss, int channel, unsigned long pos,
		    struct iov_iter *iter, unsigned long bytes)
{
	struct mt6993_spk *spk = snd_pcm_substream_chip(ss);
	int gain = READ_ONCE(spk->mic_gain);
	s32 b[256];

	if (pos + bytes > MIC_SRAM_SIZE)
		return -EINVAL;
	while (bytes) {
		size_t i, chunk = min_t(size_t, bytes, sizeof(b));

		memcpy_fromio(b, spk->sram + MIC_SRAM_OFS + pos, chunk);
		for (i = 0; i < chunk / 4; i++)
			b[i] = clamp_t(s64, (s64)b[i] << gain, S32_MIN, S32_MAX);
		if (copy_to_iter(b, chunk, iter) != chunk)
			return -EFAULT;
		pos += chunk;
		bytes -= chunk;
	}
	return 0;
}

static const struct snd_pcm_ops mic_ops = {
	.open = mic_open,
	.close = mic_close,
	.prepare = mic_prepare,
	.trigger = mic_trigger,
	.pointer = mic_pointer,
	.copy = mic_copy,
};

static int mic_gain_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *u)
{
	u->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	u->count = 1;
	u->value.integer.max = MIC_GAIN_MAX;
	return 0;
}

static int mic_gain_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.integer.value[0] = ((struct mt6993_spk *)snd_kcontrol_chip(k))->mic_gain;
	return 0;
}

static int mic_gain_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);
	long v = u->value.integer.value[0];

	if (v < 0 || v > MIC_GAIN_MAX)
		return -EINVAL;
	if (v == spk->mic_gain)
		return 0;
	spk->mic_gain = v;
	return 1;
}

static int mic_src_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *u)
{
	return snd_ctl_enum_info(u, 1, ARRAY_SIZE(mic_names), mic_names);
}

static int mic_src_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = ((struct mt6993_spk *)snd_kcontrol_chip(k))->mic_src;
	return 0;
}

static int mic_src_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);
	unsigned int v = u->value.enumerated.item[0];

	if (v >= ARRAY_SIZE(mic_names))
		return -EINVAL;
	if (v == spk->mic_src)
		return 0;
	spk->mic_src = v;		/* used from the next recording on */
	return 1;
}

static const DECLARE_TLV_DB_SCALE(mic_gain_tlv, 0, 602, 0);

static const struct snd_kcontrol_new mic_ctls[] = {
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Mic Capture Volume",
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.info = mic_gain_info,
		.get = mic_gain_get,
		.put = mic_gain_put,
		.tlv.p = mic_gain_tlv,
	}, {
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Mic Capture Source",
		.info = mic_src_info,
		.get = mic_src_get,
		.put = mic_src_put,
	},
};

/* ---- Bluetooth voice wire ----
 *
 * The MT6653 sends and takes call audio over I2S6 (GPIO237-240), not over HCI. The AFE
 * is the clock master: 8 kHz, 32-bit slots. The Bluetooth driver uses the functions
 * below; samples are 16-bit mono.
 */
#define BTV_IN_OFS		PLAY_SRAM_SIZE
#define BTV_OUT_OFS		(BTV_IN_OFS + BTV_RING)
#define BTV_RING		0x1000U		/* in: 512 frames of S32, out: 1024 of S16 */
#define BTV_FRAMES		(BTV_RING / 4)
#define BTV_IN_FRAMES		(BTV_RING / 8)
#define BTV_IN_LAG		32		/* 4 ms behind the hardware */
#define BTV_LEAD		160		/* 20 ms ahead of the hardware */
#define ETDM_IN6_CON0		0x1420
#define ETDM_OUT6_CON0		0x1600
#define ETDM_4_7_COWORK_CON2	0x1698
#define AFE_CONN020_5		0x2314		/* -> VUL1 left */
#define AFE_CONN021_5		0x2334		/* -> VUL1 right */
#define AFE_CONN148_2		0x3308		/* -> I2SOUT6 left */
#define AFE_CONN149_2		0x3328		/* -> I2SOUT6 right */
#define AFE_VUL1_BASE_MSB	0x4d90
#define AFE_VUL1_CUR		0x4d9c
#define AFE_VUL1_CON0		0x4db0
#define AFE_DL23_BASE_MSB	0x4680
#define AFE_DL23_CUR		0x468c
#define AFE_DL23_CON0		0x46a0
#define MEMIF_ON		BIT(28)

int pd2502_bt_voice_start(void);
void pd2502_bt_voice_stop(void);
bool pd2502_bt_voice_read(s16 *buf, unsigned int n);
void pd2502_bt_voice_write(const s16 *buf, unsigned int n);

static struct mt6993_spk *btv_spk;
static DEFINE_SPINLOCK(btv_lock);
static bool btv_on, btv_out_started;
static u32 btv_rd, btv_wr, btv_clr;	/* frame positions */

static u32 btv_pos(u32 reg, u32 ofs, u32 frame)
{
	u32 pos = readl(btv_spk->afe + reg) - ((u32)AUDIO_SRAM_PHYS + ofs);

	return pos < BTV_RING ? pos / frame : 0;
}

static void btv_ring_setup(u32 msb_reg, u32 ofs)
{
	u32 base = (u32)AUDIO_SRAM_PHYS + ofs;

	memset_io(btv_spk->sram + ofs, 0, BTV_RING);
	writel(0, btv_spk->afe + msb_reg);
	writel(base, btv_spk->afe + msb_reg + 0x4);
	writel(0, btv_spk->afe + msb_reg + 0x10);
	writel(base + BTV_RING - 1, btv_spk->afe + msb_reg + 0x14);
}

int pd2502_bt_voice_start(void)
{
	struct mt6993_spk *spk;
	unsigned long flags;
	int i;

	spin_lock_irqsave(&btv_lock, flags);
	spk = btv_spk;
	if (!spk || btv_on) {
		spin_unlock_irqrestore(&btv_lock, flags);
		return spk ? -EBUSY : -ENODEV;
	}
	spin_lock(&spk->lock);
	for (i = 0; i < 5; i++)
		writel(0, spk->afe + AUDIO_TOP_CON0 + i * 4);
	writel(0x375, spk->afe + AFE_APLL2_TUNER_CFG);
	afe_rmw(spk, AUDIO_ENGEN_CON0, 0, BIT(3) | BIT(1) | BIT(0));
	for (i = 237; i <= 240; i++)		/* BCK, LRCK, from chip, to chip */
		mt6993_gpio_set_mode(spk, i, 1);

	/* as for the speakers: the IN side makes the clocks, the OUT side follows */
	afe_rmw(spk, ETDM_4_7_COWORK_CON2, 0xf0f, (4 << 8) | 0xc);
	/*
	 * Initial point 5 and latch time 4. The speaker port needs 3 because of its
	 * pads; with that here every sample arrives two bits early.
	 */
	writel(0x01f090a5, spk->afe + ETDM_IN6_CON0 + 0x4);
	afe_rmw(spk, ETDM_IN6_CON0 + 0x24, 0x7fff, 4 << 10);
	writel(0x44044400, spk->afe + ETDM_IN6_CON0 + 0x8);
	writel(0x00000006, spk->afe + ETDM_IN6_CON0 + 0xc);	/* 8 kHz */
	writel(0x00000000, spk->afe + ETDM_IN6_CON0 + 0x10);
	writel(0x200184c5, spk->afe + ETDM_OUT6_CON0 + 0x4);
	writel(0x04f00406, spk->afe + ETDM_OUT6_CON0 + 0x8);
	writel(0x76543210, spk->afe + ETDM_OUT6_CON0 + 0xc);
	writel(0x00000440, spk->afe + ETDM_OUT6_CON0 + 0x10);
	writel(0x00000000, spk->afe + ETDM_OUT6_CON0 + 0x14);

	writel(BIT(6), spk->afe + AFE_CONN020_5);
	writel(BIT(7), spk->afe + AFE_CONN021_5);
	writel(BIT(14), spk->afe + AFE_CONN148_2);
	writel(BIT(15), spk->afe + AFE_CONN149_2);
	btv_ring_setup(AFE_VUL1_BASE_MSB, BTV_IN_OFS);
	btv_ring_setup(AFE_DL23_BASE_MSB, BTV_OUT_OFS);
	/* 8 kHz stereo, S32 in and S16 out */
	afe_rmw(spk, AFE_VUL1_CON0, MEMIF_ON | (0x1f << 8) | BIT(5) | BIT(4) | 7, 2);
	writel(0x00330068, spk->afe + AFE_DL23_CON0);
	writel(0x109ff801, spk->afe + ETDM_IN6_CON0);
	writel(0x109ff823, spk->afe + ETDM_OUT6_CON0);
	afe_rmw(spk, AFE_VUL1_CON0, 0, MEMIF_ON);
	afe_rmw(spk, AFE_DL23_CON0, 0, MEMIF_ON);
	btv_rd = 0;
	btv_clr = 0;
	btv_out_started = false;
	btv_on = true;
	spin_unlock(&spk->lock);
	spin_unlock_irqrestore(&btv_lock, flags);
	return 0;
}
EXPORT_SYMBOL_GPL(pd2502_bt_voice_start);

static void btv_stop_locked(void)
{
	struct mt6993_spk *spk = btv_spk;
	int i;

	lockdep_assert_held(&btv_lock);
	if (spk && btv_on) {
		spin_lock(&spk->lock);
		afe_rmw(spk, AFE_VUL1_CON0, MEMIF_ON, 0);
		afe_rmw(spk, AFE_DL23_CON0, MEMIF_ON, 0);
		afe_rmw(spk, ETDM_OUT6_CON0, BIT(0), 0);
		afe_rmw(spk, ETDM_IN6_CON0, BIT(0), 0);
		writel(0, spk->afe + AFE_CONN020_5);
		writel(0, spk->afe + AFE_CONN021_5);
		writel(0, spk->afe + AFE_CONN148_2);
		writel(0, spk->afe + AFE_CONN149_2);
		for (i = 237; i <= 240; i++)
			mt6993_gpio_set_mode(spk, i, 0);
		btv_on = false;
		spin_unlock(&spk->lock);
	}
}

void pd2502_bt_voice_stop(void)
{
	unsigned long flags;

	spin_lock_irqsave(&btv_lock, flags);
	btv_stop_locked();
	spin_unlock_irqrestore(&btv_lock, flags);
}
EXPORT_SYMBOL_GPL(pd2502_bt_voice_stop);

/* Takes exactly @n samples from the headset, or returns false if they aren't there yet. */
bool pd2502_bt_voice_read(s16 *buf, unsigned int n)
{
	unsigned long flags;
	unsigned int i;
	u32 pos;
	bool ok = false;

	spin_lock_irqsave(&btv_lock, flags);
	if (!btv_on)
		goto out;
	/* silence what has been played, so a late sender repeats nothing */
	pos = btv_pos(AFE_DL23_CUR, BTV_OUT_OFS, 4);
	for (; btv_clr != pos; btv_clr = (btv_clr + 1) % BTV_FRAMES)
		writel(0, btv_spk->sram + BTV_OUT_OFS + btv_clr * 4);

	pos = btv_pos(AFE_VUL1_CUR, BTV_IN_OFS, 8);
	/* the newest samples may not have landed in memory yet, see MIC_LAG */
	if ((pos + BTV_IN_FRAMES - btv_rd) % BTV_IN_FRAMES < n + BTV_IN_LAG)
		goto out;
	for (i = 0; i < n; i++) {
		buf[i] = readl(btv_spk->sram + BTV_IN_OFS + btv_rd * 8) >> 16;
		btv_rd = (btv_rd + 1) % BTV_IN_FRAMES;
	}
	ok = true;
out:
	spin_unlock_irqrestore(&btv_lock, flags);
	return ok;
}
EXPORT_SYMBOL_GPL(pd2502_bt_voice_read);

void pd2502_bt_voice_write(const s16 *buf, unsigned int n)
{
	unsigned long flags;
	u32 pos, lead;
	unsigned int i;

	spin_lock_irqsave(&btv_lock, flags);
	if (btv_on) {
		pos = btv_pos(AFE_DL23_CUR, BTV_OUT_OFS, 4);
		lead = (btv_wr + BTV_FRAMES - pos) % BTV_FRAMES;
		/* first packet, ran dry, or far too much queued: start over */
		if (!btv_out_started || lead < 16 || lead + n > BTV_FRAMES / 2)
			btv_wr = (pos + BTV_LEAD) % BTV_FRAMES;
		btv_out_started = true;
		for (i = 0; i < n; i++) {
			writel((u16)buf[i] | (u32)(u16)buf[i] << 16,
			       btv_spk->sram + BTV_OUT_OFS + btv_wr * 4);
			btv_wr = (btv_wr + 1) % BTV_FRAMES;
		}
	}
	spin_unlock_irqrestore(&btv_lock, flags);
}
EXPORT_SYMBOL_GPL(pd2502_bt_voice_write);

static void btv_attach(struct mt6993_spk *spk)
{
	unsigned long flags;

	spin_lock_irqsave(&btv_lock, flags);
	if (!spk)
		btv_stop_locked();
	btv_spk = spk;
	spin_unlock_irqrestore(&btv_lock, flags);
}

/* ---- phone calls ---- */

/*
 * The modem's voice comes and goes over AFE's internal PCM 1 link, no memory involved.
 * Whoever talks to the modem (md1d.py) sets "Voice Call" and then tells the modem to start
 * its speech engine at the same rate, 48 kHz.
 */
#define AFE_PCM1_INTF_CON0	0x00d0
#define AFE_PCM1_INTF_CON1	0x00d4
#define AFE_CONN116_4		0x2f10		/* modem -> I2SOUT4 left */
#define AFE_CONN117_4		0x2f30		/* modem -> I2SOUT4 right */
#define AFE_CONN_PCM1_CH1	0x2d40		/* mics -> modem, main */
#define AFE_CONN_PCM1_CH2	0x2d60		/* mics -> modem, second */

/* hardware gain 2 sits between the mics and the modem; measured: 0x200000 is 0 dB */
#define AFE_GAIN2_CON0		0x0438
#define AFE_GAIN2_CON1_R	0x043c
#define AFE_GAIN2_CON1_L	0x0440
#define AFE_GAIN2_CUR_R		0x044c
#define AFE_GAIN2_CUR_L		0x0450
#define AFE_CONN_GAIN2_CH1	0x2180
#define AFE_CONN_GAIN2_CH2	0x21a0
#define GAIN2_ON		BIT(16)

static const u32 gain2_db[VOICE_EXTRA_MAX + 1] = {	/* 1 dB steps */
	0x200000, 0x23e793, 0x28491e, 0x2d3382, 0x32b772, 0x38e7aa, 0x3fd930,
	0x47a39b, 0x506160, 0x5a3031, 0x653161, 0x718a50, 0x7f64f0,
};

static void voice_mic_route(struct mt6993_spk *spk)
{
	bool on = spk->voice && !spk->voice_mic_off;

	writel(on ? BIT(18) : 0, spk->afe + AFE_CONN_GAIN2_CH1);
	writel(on ? BIT(16) : 0, spk->afe + AFE_CONN_GAIN2_CH2);
	writel(on ? BIT(10) : 0, spk->afe + AFE_CONN_PCM1_CH1);
	writel(on ? BIT(11) : 0, spk->afe + AFE_CONN_PCM1_CH2);
}

/* caller holds lock */
static void voice_mic_extra(struct mt6993_spk *spk)
{
	u32 g = gain2_db[spk->voice == VOICE_SPEAKER ? spk->voice_spk_extra : 0];

	if (spk->voice == VOICE_OFF) {
		afe_rmw(spk, AFE_GAIN2_CON0, GAIN2_ON, 0);
		return;
	}
	if (!(readl(spk->afe + AFE_GAIN2_CON0) & GAIN2_ON)) {
		writel(0, spk->afe + AFE_GAIN2_CUR_R);
		writel(0, spk->afe + AFE_GAIN2_CUR_L);
	}
	writel(g, spk->afe + AFE_GAIN2_CON1_R);
	writel(g, spk->afe + AFE_GAIN2_CON1_L);
	writel(GAIN2_ON | 0xa, spk->afe + AFE_GAIN2_CON0);	/* 48 kHz */
}

/*
 * The other side hears the mics without the software gain recordings get, so use the uplink's
 * own: 6 dB steps, measured. On speaker the mouth is further away: one step more, and
 * voice_mic_extra() adds the rest.
 * caller holds lock
 */
static void voice_mic_boost(struct mt6993_spk *spk)
{
	int i, v = spk->voice_boost;

	if (spk->voice == VOICE_OFF)
		v = 0;
	else if (spk->voice == VOICE_SPEAKER)
		v++;
	v = min(v, VOICE_BOOST_MAX);
	for (i = 0; i < 2; i++)		/* the two mics in voice_mic_route() */
		afe_rmw(spk, AFE_ADDA_UL_CON1(i), 7 << 12, v << 12);
}

/* caller holds voice_lock */
static int voice_set(struct mt6993_spk *spk, int mode)
{
	unsigned long flags;
	int ret, old = spk->voice;

	if (mode == old)
		return 0;
	if (!old) {
		ret = mic_power(spk, true);
		if (ret)
			return ret;
	}
	spin_lock_irqsave(&spk->lock, flags);
	if (!old && !spk->running)
		mt6993_i2s_start(spk);
	spk->voice = mode;
	voice_mic_boost(spk);
	voice_mic_extra(spk);
	if (!old) {
		/* 48 kHz; the clock setup is the vendor driver's */
		afe_rmw(spk, AFE_PCM1_INTF_CON0, ~0U, 0x46 | (0xa << 3));
		afe_rmw(spk, AFE_PCM1_INTF_CON1, 0x3fc0000, 0x280000);
		voice_mic_route(spk);
		afe_rmw(spk, AFE_CONN116_4, 0, BIT(4));
		afe_rmw(spk, AFE_CONN117_4, 0, BIT(4));
		afe_rmw(spk, AFE_PCM1_INTF_CON0, 0, BIT(0));
	} else if (!mode) {
		afe_rmw(spk, AFE_PCM1_INTF_CON0, BIT(0), 0);
		afe_rmw(spk, AFE_CONN116_4, BIT(4), 0);
		afe_rmw(spk, AFE_CONN117_4, BIT(4), 0);
		voice_mic_route(spk);
		if (!spk->running)
			mt6993_i2s_stop(spk);
	}
	spin_unlock_irqrestore(&spk->lock, flags);
	aw88460_power(spk, spk->running);
	if (!mode && !spk->mic_ss)
		mic_power(spk, false);
	return 0;
}

static const char * const voice_names[] = { "Off", "Earpiece", "Speaker" };

static int voice_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *u)
{
	return snd_ctl_enum_info(u, 1, ARRAY_SIZE(voice_names), voice_names);
}

static int voice_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);

	u->value.enumerated.item[0] = spk->voice;
	return 0;
}

static int voice_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);
	unsigned int v = u->value.enumerated.item[0];
	int ret, old;

	if (v >= ARRAY_SIZE(voice_names))
		return -EINVAL;
	mutex_lock(&spk->voice_lock);
	old = spk->voice;
	ret = voice_set(spk, v);
	mutex_unlock(&spk->voice_lock);
	return ret ?: old != v;
}

static int voice_mic_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);

	u->value.integer.value[0] = !spk->voice_mic_off;
	return 0;
}

static int voice_mic_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);
	bool off = !u->value.integer.value[0];
	unsigned long flags;
	bool changed;

	mutex_lock(&spk->voice_lock);
	spin_lock_irqsave(&spk->lock, flags);
	changed = spk->voice_mic_off != off;
	spk->voice_mic_off = off;
	voice_mic_route(spk);
	spin_unlock_irqrestore(&spk->lock, flags);
	mutex_unlock(&spk->voice_lock);
	return changed;
}

static int voice_extra_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *u)
{
	u->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	u->count = 1;
	u->value.integer.min = 0;
	u->value.integer.max = VOICE_EXTRA_MAX;
	return 0;
}

static int voice_extra_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);

	u->value.integer.value[0] = spk->voice_spk_extra;
	return 0;
}

static int voice_extra_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);
	int v = clamp_t(int, u->value.integer.value[0], 0, VOICE_EXTRA_MAX);
	unsigned long flags;
	bool changed;

	mutex_lock(&spk->voice_lock);
	spin_lock_irqsave(&spk->lock, flags);
	changed = spk->voice_spk_extra != v;
	spk->voice_spk_extra = v;
	voice_mic_extra(spk);
	spin_unlock_irqrestore(&spk->lock, flags);
	mutex_unlock(&spk->voice_lock);
	return changed;
}

static int voice_boost_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *u)
{
	u->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	u->count = 1;
	u->value.integer.min = 0;
	u->value.integer.max = VOICE_BOOST_MAX;
	return 0;
}

static int voice_boost_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);

	u->value.integer.value[0] = spk->voice_boost;
	return 0;
}

static int voice_boost_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	struct mt6993_spk *spk = snd_kcontrol_chip(k);
	int v = clamp_t(int, u->value.integer.value[0], 0, VOICE_BOOST_MAX);
	unsigned long flags;
	bool changed;

	mutex_lock(&spk->voice_lock);
	spin_lock_irqsave(&spk->lock, flags);
	changed = spk->voice_boost != v;
	spk->voice_boost = v;
	voice_mic_boost(spk);
	spin_unlock_irqrestore(&spk->lock, flags);
	mutex_unlock(&spk->voice_lock);
	return changed;
}

static const DECLARE_TLV_DB_SCALE(voice_extra_tlv, 0, 100, 0);

static const struct snd_kcontrol_new voice_ctls[] = {
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Voice Call Speaker Mic Extra",
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.info = voice_extra_info,
		.get = voice_extra_get,
		.put = voice_extra_put,
		.tlv.p = voice_extra_tlv,
	}, {
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Voice Call Mic Boost",
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.tlv.p = mic_gain_tlv,
		.info = voice_boost_info,
		.get = voice_boost_get,
		.put = voice_boost_put,
	},
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Voice Call",
		.info = voice_info,
		.get = voice_get,
		.put = voice_put,
	},
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Voice Call Mic Switch",
		.info = mt6993_mute_info,
		.get = voice_mic_get,
		.put = voice_mic_put,
	},
};

static int mt6993_spk_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6993_spk *spk;
	int ret, i;

	spk = devm_kzalloc(dev, sizeof(*spk), GFP_KERNEL);
	if (!spk)
		return -ENOMEM;

	spk->pdev = pdev;
	spk->volume = 36; /* gentle -32 dB default (no jumpscares!) */
	spk->unmuted = true;
	spin_lock_init(&spk->lock);
	mutex_init(&spk->i2c_lock);
	mutex_init(&spk->voice_lock);
	hrtimer_setup(&spk->timer, mt6993_spk_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	hrtimer_setup(&spk->mic_timer, mic_timer_fn, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	spk->mic_gain = 5;	/* +30 dB */
	spk->voice_boost = 3;	/* +18 dB */
	spk->voice_spk_extra = 4;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	spk->afe = devm_ioremap(dev, AFE_BASE_PHYS, AFE_BASE_SIZE);
	spk->sram = devm_ioremap_wc(dev, AUDIO_SRAM_PHYS, AUDIO_SRAM_SIZE);
	spk->gpio = devm_ioremap(dev, GPIO_BASE_PHYS, GPIO_BASE_SIZE);
	spk->iic_wrap = devm_ioremap(dev, IIC_WRAP_S_PHYS, IIC_WRAP_S_SIZE);
	spk->i2c6 = devm_ioremap(dev, I2C6_BASE_PHYS, I2C6_BASE_SIZE);
	if (!spk->afe || !spk->sram || !spk->gpio || !spk->iic_wrap || !spk->i2c6)
		return -ENOMEM;

	aw88460_read_tuning(spk);

	/* Release both AW88460 speaker resets (GPIO 134 = 0x34 top, GPIO 35 = 0x35 bottom) */
	mutex_lock(&spk->i2c_lock);
	mt6993_i2c6_init_hw(spk);
	mt6993_gpio_set_out(spk, 134, 0);
	mt6993_gpio_set_out(spk, 35, 0);
	usleep_range(2000, 3000);
	mt6993_gpio_set_out(spk, 134, 1);
	mt6993_gpio_set_out(spk, 35, 1);
	usleep_range(5000, 8000);

	for (i = 0; i < 2; i++) {
		if (!aw88460_read16(spk, aw_addrs[i], AW88460_REG_ID, &spk->aw_id[i]))
			dev_info(dev, "AW88460 @ 0x%02x detected (chip_id=0x%04x)\n",
				 aw_addrs[i], spk->aw_id[i]);
		else
			dev_warn(dev, "AW88460 @ 0x%02x did not ACK\n", aw_addrs[i]);
	}
	aw88460_load_profile_locked(spk);
	mutex_unlock(&spk->i2c_lock);
	aw88460_power(spk, false);

	spk->mic_pmic = mic_find_pmic();
	if (!spk->mic_pmic)
		dev_warn(dev, "mic supply not found, no recording\n");

	ret = snd_card_new(dev, SNDRV_DEFAULT_IDX1, "MT6993Audio", THIS_MODULE, 0, &spk->card);
	if (ret) {
		if (spk->mic_pmic)
			put_device(&spk->mic_pmic->dev);
		return ret;
	}

	strscpy(spk->card->driver, DRV_NAME, sizeof(spk->card->driver));
	strscpy(spk->card->shortname, "Vivo X300 Pro Speakers", sizeof(spk->card->shortname));
	snprintf(spk->card->longname, sizeof(spk->card->longname),
		 "Vivo X300 Pro MT6993 AFE + Dual AW88460 (0x%04x/0x%04x)",
		 spk->aw_id[0], spk->aw_id[1]);

	ret = snd_pcm_new(spk->card, "Speakers", 0, 1, 1, &spk->pcm);
	if (ret)
		goto err_card;
	spk->pcm->private_data = spk;
	strscpy(spk->pcm->name, "MT6993 ETDM4 Stereo Speakers", sizeof(spk->pcm->name));
	snd_pcm_set_ops(spk->pcm, SNDRV_PCM_STREAM_PLAYBACK, &mt6993_pcm_ops);
	snd_pcm_set_ops(spk->pcm, SNDRV_PCM_STREAM_CAPTURE, &mic_ops);
	snd_pcm_set_managed_buffer_all(spk->pcm, SNDRV_DMA_TYPE_DEV, dev,
				       PLAY_SRAM_SIZE, PLAY_SRAM_SIZE);

	for (i = 0; i < ARRAY_SIZE(mt6993_ctls); i++) {
		ret = snd_ctl_add(spk->card, snd_ctl_new1(&mt6993_ctls[i], spk));
		if (ret)
			goto err_card;
	}

	for (i = 0; i < ARRAY_SIZE(mic_ctls); i++) {
		ret = snd_ctl_add(spk->card, snd_ctl_new1(&mic_ctls[i], spk));
		if (ret)
			goto err_card;
	}

	for (i = 0; i < ARRAY_SIZE(voice_ctls); i++) {
		ret = snd_ctl_add(spk->card, snd_ctl_new1(&voice_ctls[i], spk));
		if (ret)
			goto err_card;
	}

	ret = snd_card_register(spk->card);
	if (ret)
		goto err_card;
	btv_attach(spk);

	platform_set_drvdata(pdev, spk);
	dev_info(dev, "ALSA stereo speaker card registered (%s)\n",
		 spk->tuned ? "vivo tuning loaded" : "no tuning, amplifiers off");
	return 0;

err_card:
	snd_card_free(spk->card);
	if (spk->mic_pmic)
		put_device(&spk->mic_pmic->dev);
	return ret;
}

static void mt6993_spk_remove(struct platform_device *pdev)
{
	struct mt6993_spk *spk = platform_get_drvdata(pdev);

	hrtimer_cancel(&spk->timer);
	mutex_lock(&spk->voice_lock);
	voice_set(spk, VOICE_OFF);
	mutex_unlock(&spk->voice_lock);
	mt6993_afe_stop_hw(spk);
	aw88460_power(spk, false);
	btv_attach(NULL);
	snd_card_free(spk->card);	/* closes the streams first */
	if (spk->mic_pmic) {
		mic_power(spk, false);
		put_device(&spk->mic_pmic->dev);
	}
}

static struct platform_driver mt6993_spk_driver = {
	.probe = mt6993_spk_probe,
	.remove = mt6993_spk_remove,
	.driver = {
		.name = DRV_NAME,
	},
};

static int __init mt6993_spk_init(void)
{
	int ret;

	ret = platform_driver_register(&mt6993_spk_driver);
	if (ret)
		return ret;
	mt6993_spk_pdev = platform_device_register_simple(DRV_NAME, -1, NULL, 0);
	if (IS_ERR(mt6993_spk_pdev)) {
		platform_driver_unregister(&mt6993_spk_driver);
		return PTR_ERR(mt6993_spk_pdev);
	}
	return 0;
}

static void __exit mt6993_spk_exit(void)
{
	platform_device_unregister(mt6993_spk_pdev);
	platform_driver_unregister(&mt6993_spk_driver);
}

module_init(mt6993_spk_init);
module_exit(mt6993_spk_exit);

MODULE_DESCRIPTION("Vivo X300 Pro MT6993 AFE + Dual AW88460 Stereo Speaker Driver");
MODULE_LICENSE("GPL");
MODULE_FIRMWARE(AW88460_ACF);
