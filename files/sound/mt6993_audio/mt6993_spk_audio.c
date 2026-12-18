// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vivo X300 Pro (PD2502 / MT6993) Stereo Speaker Audio Driver
 * AFE DL0 (audio-sram@1a120000) -> ETDM_IN4/OUT4 (GPIO 108..111) -> Dual AW88460 (I2C6 @ 0x34 & 0x35)
 */

#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/module.h>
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

#include "aw88460_pd2502_music.h"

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
#define AW88460_SYSCTRL_OFF	0xc303	/* PWDN | AMPPD | HMUTE | ULS_HMUTE */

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
};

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

static void aw88460_load_profile_locked(struct mt6993_spk *spk)
{
	size_t n;

	if (spk->aw_id[0]) {
		for (n = 0; n < ARRAY_SIZE(aw88460_music_top_0x34); n++)
			aw88460_write16(spk, AW88460_ADDR_TOP,
					aw88460_music_top_0x34[n].reg,
					aw88460_music_top_0x34[n].val);
	}
	if (spk->aw_id[1]) {
		for (n = 0; n < ARRAY_SIZE(aw88460_music_bot_0x35); n++)
			aw88460_write16(spk, AW88460_ADDR_BOT,
					aw88460_music_bot_0x35[n].reg,
					aw88460_music_bot_0x35[n].val);
	}
	aw88460_apply_volume_locked(spk);
}

static void aw88460_power(struct mt6993_spk *spk, bool on)
{
	int i;

	mutex_lock(&spk->i2c_lock);
	mt6993_i2c6_init_hw(spk);

	if (on && spk->unmuted) {
		aw88460_apply_volume_locked(spk);
		for (i = 0; i < 2; i++) {
			if (spk->aw_id[i])
				aw88460_write16(spk, aw_addrs[i], AW88460_REG_SYSCTRL,
						AW88460_SYSCTRL_ON);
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

static void mt6993_afe_start_hw(struct mt6993_spk *spk)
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

	/* Route DL0_CH1 -> I2SOUT4_CH1, DL0_CH2 -> I2SOUT4_CH2 */
	writel(readl(spk->afe + AFE_CONN116_1) | BIT(0), spk->afe + AFE_CONN116_1);
	writel(readl(spk->afe + AFE_CONN117_1) | BIT(1), spk->afe + AFE_CONN117_1);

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
	writel(readl(spk->afe + ETDM_OUT4_CON0) & ~BIT(0), spk->afe + ETDM_OUT4_CON0);
	writel(readl(spk->afe + ETDM_IN4_CON0) & ~BIT(0), spk->afe + ETDM_IN4_CON0);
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
	.buffer_bytes_max = AUDIO_SRAM_SIZE,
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

	spk->buf_bytes = min_t(u32, snd_pcm_lib_buffer_bytes(ss), AUDIO_SRAM_SIZE);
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

	if (pos + bytes > AUDIO_SRAM_SIZE)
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

	if (pos + count > AUDIO_SRAM_SIZE)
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
	hrtimer_setup(&spk->timer, mt6993_spk_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);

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

	ret = snd_card_new(dev, SNDRV_DEFAULT_IDX1, "MT6993Audio", THIS_MODULE, 0, &spk->card);
	if (ret)
		return ret;

	strscpy(spk->card->driver, DRV_NAME, sizeof(spk->card->driver));
	strscpy(spk->card->shortname, "Vivo X300 Pro Speakers", sizeof(spk->card->shortname));
	snprintf(spk->card->longname, sizeof(spk->card->longname),
		 "Vivo X300 Pro MT6993 AFE + Dual AW88460 (0x%04x/0x%04x)",
		 spk->aw_id[0], spk->aw_id[1]);

	ret = snd_pcm_new(spk->card, "Speakers", 0, 1, 0, &spk->pcm);
	if (ret)
		goto err_card;
	spk->pcm->private_data = spk;
	strscpy(spk->pcm->name, "MT6993 ETDM4 Stereo Speakers", sizeof(spk->pcm->name));
	snd_pcm_set_ops(spk->pcm, SNDRV_PCM_STREAM_PLAYBACK, &mt6993_pcm_ops);
	snd_pcm_set_managed_buffer_all(spk->pcm, SNDRV_DMA_TYPE_DEV, dev,
				       AUDIO_SRAM_SIZE, AUDIO_SRAM_SIZE);

	for (i = 0; i < ARRAY_SIZE(mt6993_ctls); i++) {
		ret = snd_ctl_add(spk->card, snd_ctl_new1(&mt6993_ctls[i], spk));
		if (ret)
			goto err_card;
	}

	ret = snd_card_register(spk->card);
	if (ret)
		goto err_card;

	platform_set_drvdata(pdev, spk);
	dev_info(dev, "ALSA stereo speaker card registered (Vivo Music profile loaded)\n");
	return 0;

err_card:
	snd_card_free(spk->card);
	return ret;
}

static void mt6993_spk_remove(struct platform_device *pdev)
{
	struct mt6993_spk *spk = platform_get_drvdata(pdev);

	hrtimer_cancel(&spk->timer);
	mt6993_afe_stop_hw(spk);
	aw88460_power(spk, false);
	snd_card_free(spk->card);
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
