// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6653 Bluetooth on the vivo PD2502 (MT6993): UART3 through the UART hub in bypass.
 *
 * The SSPM firmware owns the hub. When the hub wakes it moves the UART3 clock from
 * 26 to 208 MHz without telling the clock framework, so the hub is requested first,
 * held awake for as long as the chip is in use, and the baud rate is derived from
 * 208 MHz.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irqdomain.h>
#include <linux/hex.h>
#include <linux/hrtimer.h>
#include <linux/if_ether.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_clk.h>
#include <linux/platform_device.h>
#include <linux/unaligned.h>
#include <dt-bindings/interrupt-controller/arm-gic.h>
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>

#define DRV "btmt6653"
#define BOOT_TRIES 3
#define VOICE_SAMPLES 60		/* one HCI voice packet: 7.5 ms at 8 kHz */
#define FW_NAME "mediatek/mt6653/BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin"

static unsigned int speed = 4000000;
module_param(speed, uint, 0444);
MODULE_PARM_DESC(speed, "UART speed after start-up: 115200, 921600, 3000000 or 4000000");
static char *bdaddr;
module_param(bdaddr, charp, 0444);
MODULE_PARM_DESC(bdaddr, "Bluetooth address, aa:bb:cc:dd:ee:ff");
static bool flow = true;
module_param(flow, bool, 0444);
MODULE_PARM_DESC(flow, "XON/XOFF flow control handled by the UARTs, as stock");
static int final = 0x01;
module_param(final, int, 0444);
MODULE_PARM_DESC(final, "link settings byte once the firmware runs; bit 0 no CRC, bit 1 no RHW, bit 5 no HW mode");
static bool idle_hub = true;
module_param(idle_hub, bool, 0644);
MODULE_PARM_DESC(idle_hub, "let the UART hub sleep while Bluetooth is off");

#define HUB_CLK_HZ	208000000UL

/* UART3 */
#define U_DATA		0x00
#define U_IER		0x04
#define U_FCR		0x08	/* IIR on read */
#define U_LCR		0x0c
#define U_MCR		0x10
#define U_LSR		0x14
#define U_HIGHS		0x24
#define U_SAMPLE_COUNT	0x28
#define U_SAMPLE_POINT	0x2c
#define U_ESCAPE_DAT	0x40
#define U_ESCAPE_EN	0x44
#define U_FRACDIV_L	0x54
#define U_FRACDIV_M	0x58
#define U_DLL		0x90
#define U_DLM		0x94
#define U_EFR		0x98
#define U_FEATURE_SEL	0x9c
#define U_XON1		0xa0
#define U_XON2		0xa4
#define U_XOFF1		0xa8
#define U_XOFF2		0xac
#define IER_RDI		0x01
#define IER_THRI	0x02
#define IER_RLSI	0x04
#define LSR_DR		0x01
#define LSR_ERR		0x1e
#define LSR_THRE	0x20
#define LSR_TEMT	0x40

/* hub */
#define H_DEV0_STA	0x00
#define H_DEV0_STA_SET	0x04
#define H_DEV0_STA_CLR	0x08
#define H_CON2		0xc8
#define H_READY		BIT(9)
#define H_BYPASS	BIT(2)

/* firmware image */
#define FW_HDR		32
#define FW_GD		64
#define FW_MAP		64
#define FW_SPEC_LEN	52
#define FW_CHUNK	1978

struct bt6653 {
	struct platform_device *pdev;
	void __iomem *uart, *hub, *pio, *tm1, *top, *peri;
	struct clk *clk[4];
	struct gpio_desc *rst;
	u32 lsr_err;
	u8 rx[1100];		/* polled mode: last packet */
	int rx_len;
	const struct firmware *fw;	/* kept: the chip asks for sections at run time */
	int reload_req;		/* section index the chip asked for, -1: none */
	bool forward;		/* polled mode while hci0 is up: pass packets on */

	struct hci_dev *hdev;
	bdaddr_t addr;
	bool have_addr;
	bool fw_ready;		/* firmware running, boot loader gone */
	int irq;
	spinlock_t lock;	/* UART registers and the state below, IRQ mode */
	u32 ier;
	struct sk_buff_head txq, rxq;
	struct sk_buff *tx_skb;
	struct sk_buff *rx_skb;
	unsigned int rx_hdr, rx_want;
	unsigned long skipped, line_errors, irqs, fills;
	struct work_struct rx_work;
	struct work_struct reload_work;
	bool irq_on;
	int crash_lines;

	/* call audio, see bt_voice_event() */
	struct hrtimer voice_timer;
	bool voice;
	u16 voice_handle;
	unsigned long voice_rx, voice_tx;
	int voice_level, voice_gain;	/* 8.8 fixed point */
	s16 voice_held[VOICE_SAMPLES];
};

static struct bt6653 bt;

static int str2ba_strict(const char *s, bdaddr_t *ba)
{
	u8 m[6];
	int i;

	if (!mac_pton(s, m))
		return -EINVAL;
	for (i = 0; i < 6; i++)
		ba->b[i] = m[5 - i];
	return 0;
}

static struct gpiod_lookup_table bt_gpios = {
	.dev_id = DRV,
	.table = { GPIO_LOOKUP("pinctrl_paris", 249, "rst", GPIO_ACTIVE_HIGH), {} },
};

static struct clk *bt_get_clk(const char *compat, u32 id)
{
	struct of_phandle_args a = { .args_count = 1, .args = { id } };
	struct clk *c;
	int ret;

	a.np = of_find_compatible_node(NULL, NULL, compat);
	if (!a.np)
		return ERR_PTR(-ENODEV);
	c = of_clk_get_from_provider(&a);
	of_node_put(a.np);
	if (IS_ERR(c))
		return c;
	ret = clk_prepare_enable(c);
	if (ret) {
		clk_put(c);
		return ERR_PTR(ret);
	}
	return c;
}

/* ---- pins: the mainline table lists only the GPIO function ---- */

static void pin_mode(unsigned int pin, unsigned int mode)
{
	unsigned int reg = 0x300 + pin / 4 * 0x10, shift = pin % 4 * 8;

	writel((readl(bt.pio + reg) & ~(0x1f << shift)) | (mode << shift), bt.pio + reg);
}

static void pin_pull_up(unsigned int pin)
{
	u32 bit = BIT(pin == 241 ? 6 : 5);

	writel(readl(bt.tm1 + 0xb0) & ~bit, bt.tm1 + 0xb0);
	writel(readl(bt.tm1 + 0xc0) | bit, bt.tm1 + 0xc0);
}

/* ---- UART ---- */

/*
 * Reset the UART block. An XOFF from the chip stays latched in it: if the XON gets
 * lost, nothing is sent any more, not even after the chip itself was reset.
 */
static void uart_reset(void)
{
	writel(BIT(22), bt.peri + 0x4);
	readl(bt.peri + 0x4);
	udelay(10);
	writel(BIT(22), bt.peri + 0x8);
	readl(bt.peri + 0x8);
	udelay(10);
}

static void uart_set_speed(unsigned int baud)
{
	unsigned int quot = DIV_ROUND_UP(HUB_CLK_HZ, 256UL * baud);
	unsigned int count = DIV_ROUND_CLOSEST(HUB_CLK_HZ, quot * baud);

	writel(0, bt.uart + U_IER);
	writel(1, bt.uart + U_FEATURE_SEL);
	writel(3, bt.uart + U_HIGHS);
	writel(quot, bt.uart + U_DLL);
	writel(0, bt.uart + U_DLM);
	writel(count - 1, bt.uart + U_SAMPLE_COUNT);
	writel((count >> 1) - 1, bt.uart + U_SAMPLE_POINT);
	writel(0, bt.uart + U_FRACDIV_L);
	writel(0, bt.uart + U_FRACDIV_M);
	writel(0x03, bt.uart + U_LCR);
	writel(0x47, bt.uart + U_FCR);
	writel(0x02, bt.uart + U_MCR);
}

/* XON/XOFF in hardware on both ends; data bytes that collide are sent escaped. */
static void uart_set_flow(bool on)
{
	writel(0xdb, bt.uart + U_ESCAPE_DAT);
	writel(on, bt.uart + U_ESCAPE_EN);
	writel(1, bt.uart + U_FEATURE_SEL);
	writel(0x11, bt.uart + U_XON1);
	writel(0x11, bt.uart + U_XON2);
	writel(0x13, bt.uart + U_XOFF1);
	writel(0x13, bt.uart + U_XOFF2);
	writel(on ? 0x1a : 0x10, bt.uart + U_EFR);
	writel(0, bt.uart + U_FEATURE_SEL);
}

static int uart_write(const u8 *p, size_t n)
{
	while (n) {
		ktime_t end = ktime_add_ms(ktime_get(), 1000);	/* may be paused */
		size_t burst = min_t(size_t, n, 8);

		/*
		 * Top the FIFO (32 bytes) up before it runs dry. The fill level in
		 * 0x70 lags behind the last writes, so leave room for one more
		 * burst: 16 at a time overflowed and silently lost bytes.
		 */
		while ((readl(bt.uart + 0x70) & 0x1f) > 8) {
			if (ktime_after(ktime_get(), end))
				return -ETIMEDOUT;
			cpu_relax();
		}
		n -= burst;
		while (burst--)
			writel(*p++, bt.uart + U_DATA);
		cond_resched();
	}
	return 0;
}

static void uart_drain(void)
{
	ktime_t end = ktime_add_ms(ktime_get(), 100);

	while (!(readl(bt.uart + U_LSR) & LSR_TEMT) && ktime_before(ktime_get(), end))
		cpu_relax();
}

static int uart_getc(ktime_t end)
{
	unsigned int spins = 0;

	for (;;) {
		u32 lsr = readl(bt.uart + U_LSR);

		bt.lsr_err |= lsr & LSR_ERR;
		if (lsr & LSR_DR)
			return readl(bt.uart + U_DATA) & 0xff;
		if (ktime_after(ktime_get(), end))
			return -ETIMEDOUT;
		/* bytes inside a packet follow at once; sleep only once the line is quiet */
		if (++spins > 2000)
			usleep_range(20, 40);
	}
}

/* Read one H4 packet into bt.rx, type byte first. */
static int h4_read(unsigned int ms)
{
	ktime_t end = ktime_add_ms(ktime_get(), ms);
	int c, hdr, want, i;

	do {
		c = uart_getc(end);
		if (c < 0)
			return c;
	} while (c != 0x04 && c != 0x02);	/* 0xff / 0x00 are wake-up filler */

	bt.rx[0] = c;
	hdr = c == 0x04 ? 2 : 4;
	for (i = 1; i <= hdr; i++) {
		c = uart_getc(end);
		if (c < 0)
			return c;
		bt.rx[i] = c;
	}
	want = hdr == 2 ? bt.rx[2] : get_unaligned_le16(&bt.rx[3]);
	if (want + hdr + 1 > sizeof(bt.rx))
		return -EMSGSIZE;
	for (i = 0; i < want; i++) {
		c = uart_getc(end);
		if (c < 0)
			return c;
		bt.rx[hdr + 1 + i] = c;
	}
	bt.rx_len = want + hdr + 1;
	return 0;
}

/*
 * "Command complete" for the made-up opcode 0xfe01: the firmware wants another
 * section, the last byte is its index. Start-up and run-time code share RAM, so
 * this always happens once after power on; until it is served, the chip hangs
 * on every standard command that has parameters.
 */
static const u8 reload_evt[] = { 0x04, 0x0e, 0x04, 0x01, 0x01, 0xfe };

/* A packet the polled code did not wait for. */
static void bt_other_packet(const char *what)
{
	struct sk_buff *skb;

	if (bt.rx_len == 7 && !memcmp(bt.rx, reload_evt, sizeof(reload_evt))) {
		bt.reload_req = bt.rx[6];
		return;
	}
	if (!bt.forward) {
		pr_info(DRV ": %s: other packet: %*ph\n", what, min(bt.rx_len, 40), bt.rx);
		return;
	}
	skb = bt_skb_alloc(bt.rx_len, GFP_KERNEL);
	if (!skb)
		return;
	hci_skb_pkt_type(skb) = bt.rx[0];
	skb_put_data(skb, bt.rx + 1, bt.rx_len - 1);
	skb_queue_tail(&bt.rxq, skb);
	queue_work(system_highpri_wq, &bt.rx_work);
}

/* Send a command and wait for an event that starts with evt. */
static int bt_cmd(const char *what, const u8 *tx, size_t n, const u8 *evt, size_t en,
		  unsigned int ms, bool quiet)
{
	int ret, i;

	bt.lsr_err = 0;
	ret = uart_write(tx, n);
	for (i = 0; !ret && i < 8; i++) {
		ret = h4_read(ms);
		if (ret)
			break;
		if (bt.rx_len >= en && !memcmp(bt.rx, evt, en)) {
			if (!quiet)
				pr_info(DRV ": %s: ok: %*ph\n", what, min(bt.rx_len, 40), bt.rx);
			return 0;
		}
		bt_other_packet(what);
	}
	pr_err(DRV ": %s failed (%d), lsr errors 0x%x\n", what, ret, bt.lsr_err);
	return ret ?: -EPROTO;
}

/* ---- chip ---- */

static int bt_change_speed(unsigned int baud, u8 setting)
{
	static const u8 evt[] = { 0x04, 0xe4, 0x06, 0x02, 0x04, 0x02, 0x00, 0x00, 0x01 };
	static const u8 wake_evt[] = { 0x04, 0xe4, 0x07, 0x02, 0x03, 0x03, 0x00, 0x00, 0x03 };
	/* last byte: CRC and hub reliability layer off, as stock before the download */
	u8 cmd[] = { 0x01, 0x6f, 0xfc, 0x0a, 0x01, 0x04, 0x06, 0x00, 0x01, 0, 0, 0, 0x00, 0x03 };
	static const u8 wake = 0xff;
	int ret;

	put_unaligned_le24(baud, &cmd[9]);
	cmd[12] = flow ? 0x80 : 0;
	cmd[13] = setting;
	ret = bt_cmd("set speed", cmd, sizeof(cmd), evt, sizeof(evt), 500, false);
	if (ret)
		return ret;
	uart_drain();
	uart_set_speed(baud);
	uart_set_flow(flow);
	usleep_range(1000, 1500);
	return bt_cmd("wake at new speed", &wake, 1, wake_evt, sizeof(wake_evt), 500, false);
}

/* The form for sections without the raw stream flag: numbered WMT packets. */
static int bt_send_chunks(const u8 *data, u32 len)
{
	static const u8 evt[] = { 0x04, 0xe4, 0x05, 0x02, 0x01, 0x01, 0x00, 0x00 };
	static u8 pkt[FW_CHUNK + 10];
	u32 pos, n;
	int ret;

	for (pos = 0; pos < len; pos += n) {
		n = min_t(u32, len - pos, FW_CHUNK);
		pkt[0] = 0x02;
		pkt[1] = 0x6f;
		pkt[2] = 0xfc;
		put_unaligned_le16(n + 5, &pkt[3]);
		pkt[5] = 0x01;
		pkt[6] = 0x01;
		put_unaligned_le16(n + 1, &pkt[7]);
		pkt[9] = pos + n == len ? 3 : pos ? 2 : 1;
		memcpy(&pkt[10], data + pos, n);
		ret = bt_cmd("section data", pkt, n + 10, evt, sizeof(evt), 1000, true);
		if (ret)
			return ret;
	}
	return 0;
}

static int bt_load_section(const struct firmware *fw, int idx)
{
	static const u8 evt[] = { 0x04, 0xe4, 0x05, 0x02, 0x01, 0x01, 0x00 };
	static const u8 done[] = { 0x02, 0x6f, 0xfc, 0x05, 0x00, 0x01, 0x01, 0x01, 0x00, 0x03 };
	const u8 *map = fw->data + FW_HDR + FW_GD + idx * FW_MAP;
	u32 off = get_unaligned_le32(map + 4), len = get_unaligned_le32(map + 16);
	u8 cmd[10 + FW_SPEC_LEN] = { 0x01, 0x6f, 0xfc, FW_SPEC_LEN + 6, 0x01, 0x01,
				     FW_SPEC_LEN + 2, 0x00, 0x00 };
	/* only the boot loader takes the raw stream, running firmware crashes on it */
	bool raw = map[32] == 1 && !bt.fw_ready;
	ktime_t t0;
	int ret, tries;

	if (!len)
		return 0;
	if ((u64)off + len > fw->size)
		return -EINVAL;
	cmd[9] = raw;
	memcpy(&cmd[10], map + 12, FW_SPEC_LEN);

	for (tries = 0; tries < 20; tries++) {
		ret = bt_cmd("section start", cmd, sizeof(cmd), evt, sizeof(evt), 500, true);
		if (ret)
			return ret;
		if (bt.rx[7] != 1)
			break;
		msleep(100);			/* held by the other core */
	}
	if (bt.rx[7] == 2) {
		pr_info(DRV ": section %d already loaded\n", idx);
		return 0;
	}
	if (bt.rx[7]) {
		pr_err(DRV ": section %d refused, status %u\n", idx, bt.rx[7]);
		return -EIO;
	}

	t0 = ktime_get();
	if (!raw) {
		ret = bt_send_chunks(fw->data + off, len);
		if (!ret)
			pr_info(DRV ": section %d: %u bytes in %lld ms on request\n", idx, len,
				ktime_ms_delta(ktime_get(), t0));
		return ret;
	}
	ret = uart_write(fw->data + off, len);
	if (ret)
		return ret;
	uart_drain();
	usleep_range(1000, 1500);
	ret = bt_cmd("section end", done, sizeof(done), evt, sizeof(evt), 2000, true);
	if (ret) {
		/* mcr bit 7: the chip paused us and never resumed */
		pr_err(DRV ": section %d: %lld ms, lsr 0x%x mcr 0x%x fifo 0x%x\n", idx,
		       ktime_ms_delta(ktime_get(), t0), readl(bt.uart + U_LSR),
		       readl(bt.uart + U_MCR), readl(bt.uart + 0x70));
		return ret;
	}
	pr_info(DRV ": section %d: %u bytes in %lld ms, status %u\n", idx, len,
		ktime_ms_delta(ktime_get(), t0), bt.rx[7]);
	return bt.rx[7] ? -EIO : 0;
}

static const u8 *fw_map(int s)
{
	return bt.fw->data + FW_HDR + FW_GD + s * FW_MAP;
}

static int fw_sections(void)
{
	return get_unaligned_le32(bt.fw->data + FW_HDR + 12);
}

static int bt_get_firmware(void)
{
	size_t size;
	int ret;

	if (bt.fw)
		return 0;
	ret = request_firmware(&bt.fw, FW_NAME, &bt.pdev->dev);
	if (ret) {
		bt.fw = NULL;
		return ret;
	}
	size = bt.fw->size;
	if (size < FW_HDR + FW_GD || fw_sections() < 1 || fw_sections() > 64 ||
	    size < FW_HDR + FW_GD + fw_sections() * FW_MAP) {
		release_firmware(bt.fw);
		bt.fw = NULL;
		return -EINVAL;
	}
	pr_info(DRV ": firmware %.14s, %d sections\n", bt.fw->data, fw_sections());
	return 0;
}

static int bt_load_index(int index)
{
	int s, ret = -ENOENT;

	bt.reload_req = -1;
	for (s = 0; s < fw_sections(); s++) {
		if (get_unaligned_le32(fw_map(s) + 16) && fw_map(s)[34] == index) {
			ret = bt_load_section(bt.fw, s);
			break;
		}
	}
	if (ret)
		pr_err(DRV ": section with index 0x%x not loaded (%d)\n", index, ret);
	return ret;
}

/*
 * Crystal trim, sent before the download. The 25 bytes are per phone (NVRAM file
 * CONNXO: le16 length, then the data); the last word describes the board.
 */
static int bt_send_xo(void)
{
	static const u8 evt[] = { 0x04, 0xe4 };
	u8 cmd[11 + 64] = { 0x01, 0x6f, 0xfc, 0x47, 0x01, 0x19, 0x43, 0x00, 0x01, 0x00, 0x00 };
	const struct firmware *xo;

	if (!firmware_request_nowarn(&xo, "mediatek/mt6653/CONNXO", &bt.pdev->dev)) {
		if (xo->size >= 27 && get_unaligned_le16(xo->data) == 25)
			memcpy(&cmd[11], xo->data + 2, 25);
		else
			pr_warn(DRV ": CONNXO has an unknown format, ignored\n");
		release_firmware(xo);
	} else {
		pr_info(DRV ": no crystal trim file\n");
	}
	put_unaligned_le32(0x00158000, &cmd[11 + 60]);
	return bt_cmd("crystal trim", cmd, sizeof(cmd), evt, sizeof(evt), 500, false);
}

/*
 * Antenna front end of the PD2502, stock overlay entry "vc536421_qm45655_ps".
 * Sent between the two parts of the download, before the chip calibrates.
 */
static int bt_send_fem(void)
{
	static const u8 evt[] = { 0x04, 0xe4, 0x06, 0x02, 0x55, 0x02, 0x00 };
	static const u8 table[] = {
		0x03, 0x20,				/* efem-mode, rx-mode */
		0x85, 0x80, 0x80, 0x80, 0x80,		/* ant-cnt, dpdt-sp3t, spdt, bt-wf-usage, spdt-2 */
		0,					/* no SPDT pins */
		2,					/* front-end chips: id, flag, pins, states */
		0x03, 0x00, 0x05, 0x00, 0, 0, 0, 0, 4, 16,	/* vc536421, 2.4 GHz */
		0x06, 0x00, 0x03, 0x00, 0, 0, 0, 0, 4, 12,	/* qm45655, 5/6 GHz */
		0x03, 0x02, 0x04, 0x0e,
		0x0a, 0x0b, 0x0c, 0x01,
		0x00, 0x08, 0x10, 0x00, 0x11, 0x0a, 0x12, 0x02,
		0x20, 0x0f, 0x21, 0x07, 0x22, 0x09, 0x23, 0x05,
		0x24, 0x0b, 0x25, 0x03, 0x26, 0x0d, 0x27, 0x01,
		0x9f, 0x0c, 0x90, 0x04, 0x91, 0x0e, 0x92, 0x06,
		0x00, 0x00, 0x10, 0x0a, 0x11, 0x08, 0x12, 0x02,
		0x20, 0x07, 0x21, 0x04, 0x22, 0x05, 0x23, 0x03,
		0x24, 0x06, 0x25, 0x01, 0x90, 0x0f, 0x91, 0x03,
		0, 0, 0, 0,				/* layout flag */
		4,					/* layouts: Wi-Fi path, BT path, chip, pins */
		0x00, 0x50, 0, 4,
		0x01, 0x51, 0, 4,
		0x10, 0xff, 1, 4,
		0x11, 0xff, 1, 4,
		4, 0x03, 0, 5, 0x02, 0, 6, 0x04, 0, 7, 0x0e, 0,
		18, 0x03, 0, 19, 0x02, 0, 20, 0x04, 0, 21, 0x0e, 0,
		8, 0x0a, 0, 9, 0x0b, 0, 10, 0x0c, 0, 11, 0x01, 0,
		14, 0x0a, 0, 15, 0x0b, 0, 16, 0x0c, 0, 17, 0x01, 0,
	};
	u8 cmd[11 + sizeof(table)] = { 0x02, 0x6f, 0xfc, 0, 0, 0x01, 0x55, 0, 0, 0x01, 0x00 };

	put_unaligned_le16(sizeof(cmd) - 5, &cmd[3]);
	put_unaligned_le16(sizeof(cmd) - 9, &cmd[7]);
	memcpy(&cmd[11], table, sizeof(table));
	return bt_cmd("antenna table", cmd, sizeof(cmd), evt, sizeof(evt), 1000, false);
}

static int bt_load_firmware(void)
{
	/* stock order for MT6653: by type, then the system RAM code by index */
	static const u32 types[] = { 0x2, 0x3, 0x80, 0x90, 0x10000 };
	int ret, i, s;

	ret = bt_get_firmware();
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(types); i++) {
		for (s = 0; s < fw_sections(); s++)
			if (get_unaligned_le32(fw_map(s) + 28) == types[i])
				break;
		if (s == fw_sections())
			continue;
		ret = bt_load_section(bt.fw, s);
		if (!ret && types[i] == 0x3)
			ret = bt_send_fem();
		if (ret)
			return ret;
	}
	return bt_load_index(3);
}

static int bt_hub_get(void)
{
	int i;

	writel(0x3, bt.hub + H_DEV0_STA_SET);
	for (i = 0; i < 100; i++) {
		/* ready, and the UART clock already moved to 208 MHz */
		if ((readl(bt.hub + H_DEV0_STA) & H_READY) &&
		    ((readl(bt.top + 0x100) >> 24) & 3) == 3)
			break;
		usleep_range(1000, 1200);
	}
	if (i == 100) {
		pr_err(DRV ": hub did not wake (sta 0x%x, mux 0x%x)\n",
		       readl(bt.hub + H_DEV0_STA), readl(bt.top + 0x100));
		return -EIO;
	}
	usleep_range(2000, 2500);
	writel(readl(bt.hub + H_CON2) | H_BYPASS, bt.hub + H_CON2);
	return 0;
}

static void bt_hub_put(void)
{
	writel(0xf, bt.hub + H_DEV0_STA_CLR);
}

static int bt_power(bool on)
{
	const u8 cmd[] = { 0x01, 0x6f, 0xfc, 0x06, 0x01, 0x06, 0x02, 0x00, 0x00, on };
	static const u8 evt[] = { 0x04, 0xe4, 0x05, 0x02, 0x06, 0x01, 0x00 };
	int ret, i;

	for (i = 0; i < 20; i++) {
		ret = bt_cmd(on ? "power on" : "power off", cmd, sizeof(cmd), evt, sizeof(evt),
			     3000, true);
		if (ret || bt.rx[7] != 2)	/* 2: still busy */
			break;
		msleep(50);
	}
	if (!ret && bt.rx[7]) {
		pr_err(DRV ": power %s status %u\n", on ? "on" : "off", bt.rx[7]);
		ret = -EIO;
	}
	return ret;
}

/* Reset the chip and load its firmware. Hub awake, polled mode. */
static int bt_boot(void)
{
	static const u8 query[] = { 0x01, 0x6f, 0xfc, 0x05, 0x01, 0x04, 0x01, 0x00, 0x02 };
	static const u8 query_evt[] = { 0x04, 0xe4, 0x0a, 0x02, 0x04, 0x06, 0x00, 0x00, 0x02 };
	static const u8 id[] = { 0x01, 0x6f, 0xfc, 0x05, 0x01, 0x04, 0x01, 0x00, 0x09 };
	static const u8 id_evt[] = { 0x04, 0xe4, 0x0a, 0x02, 0x04, 0x06, 0x00, 0x00, 0x09, 0x53, 0x66 };
	int ret;

	bt.fw_ready = false;
	gpiod_set_value_cansleep(bt.rst, 0);
	/* stock order: pull-ups, TX to the UART, reset high, wait, RX to the UART */
	pin_pull_up(241);
	pin_pull_up(242);
	pin_mode(241, 0);
	pin_mode(242, 0);
	msleep(50);
	uart_reset();
	uart_set_speed(115200);
	uart_set_flow(false);
	pin_mode(241, 1);
	msleep(20);
	gpiod_set_value_cansleep(bt.rst, 1);
	msleep(150);
	pin_mode(242, 1);
	writel(0x47, bt.uart + U_FCR);

	ret = bt_cmd("query", query, sizeof(query), query_evt, sizeof(query_evt), 300, true);
	if (!ret)
		ret = bt_cmd("chip id", id, sizeof(id), id_evt, sizeof(id_evt), 300, true);
	if (!ret && speed != 115200)
		ret = bt_change_speed(speed, 0x03);
	if (!ret)
		ret = bt_send_xo();
	if (!ret)
		ret = bt_load_firmware();
	if (ret)
		return ret;
	bt.fw_ready = true;
	msleep(100);
	/* the running firmware needs the link settings again */
	return bt_change_speed(speed, final);
}

/* ---- HCI, IRQ driven ---- */

static void bt_rx_byte(u8 c)
{
	struct sk_buff *skb = bt.rx_skb;

	if (!skb) {
		switch (c) {
		case HCI_EVENT_PKT:
			bt.rx_hdr = HCI_EVENT_HDR_SIZE;
			break;
		case HCI_ACLDATA_PKT:
			bt.rx_hdr = HCI_ACL_HDR_SIZE;
			break;
		case HCI_SCODATA_PKT:
			bt.rx_hdr = HCI_SCO_HDR_SIZE;
			break;
		case HCI_ISODATA_PKT:
			bt.rx_hdr = HCI_ISO_HDR_SIZE;
			break;
		default:		/* 0xff / 0xf0 / 0x00: the chip waking the host */
			bt.skipped++;
			return;
		}
		skb = bt_skb_alloc(HCI_MAX_FRAME_SIZE, GFP_ATOMIC);
		if (!skb) {
			bt.hdev->stat.err_rx++;
			return;
		}
		hci_skb_pkt_type(skb) = c;
		bt.rx_skb = skb;
		bt.rx_want = bt.rx_hdr;
		return;
	}

	skb_put_u8(skb, c);
	if (skb->len < bt.rx_want)
		return;
	if (skb->len == bt.rx_hdr) {
		unsigned int len;

		switch (hci_skb_pkt_type(skb)) {
		case HCI_ACLDATA_PKT:
			len = get_unaligned_le16(skb->data + 2);
			break;
		case HCI_ISODATA_PKT:
			len = get_unaligned_le16(skb->data + 2) & 0x3fff;
			break;
		case HCI_SCODATA_PKT:
			len = skb->data[2];
			break;
		default:
			len = skb->data[1];
		}
		if (len > skb_tailroom(skb)) {	/* lost sync */
			bt.hdev->stat.err_rx++;
			kfree_skb(skb);
			bt.rx_skb = NULL;
			return;
		}
		bt.rx_want += len;
		if (len)
			return;
	}
	bt.rx_skb = NULL;
	if (hci_skb_pkt_type(skb) == HCI_EVENT_PKT && skb->len == 6 &&
	    !memcmp(skb->data, reload_evt + 1, sizeof(reload_evt) - 1)) {
		/* nothing else may go out now: hand the UART to the worker */
		bt.reload_req = skb->data[5];
		dev_kfree_skb_irq(skb);
		bt.ier = 0;
		writel(0, bt.uart + U_IER);
		queue_work(system_dfl_wq, &bt.reload_work);
		return;
	}
	skb_queue_tail(&bt.rxq, skb);
	queue_work(system_highpri_wq, &bt.rx_work);
}

/* The chip asked for a section while hci0 is up. bt.ier is 0, so we own the UART. */
static void bt_reload_work(struct work_struct *work)
{
	unsigned long flags;

	if (bt.tx_skb) {		/* finish the packet that was going out */
		uart_write(bt.tx_skb->data, bt.tx_skb->len);
		kfree_skb(bt.tx_skb);
		bt.tx_skb = NULL;
	}
	bt.forward = true;
	while (bt.reload_req >= 0)
		if (bt_load_index(bt.reload_req))
			break;
	bt.forward = false;

	spin_lock_irqsave(&bt.lock, flags);
	if (bt.irq_on) {
		bt.ier = IER_RDI | IER_RLSI;
		if (!skb_queue_empty(&bt.txq))
			bt.ier |= IER_THRI;
		writel(bt.ier, bt.uart + U_IER);
	}
	spin_unlock_irqrestore(&bt.lock, flags);
}

/* ---- call audio ----
 *
 * The chip has call audio on an I2S wire to the sound block instead of in HCI packets,
 * and stops taking any UART data once it is sent one. The sound driver runs the wire;
 * here its samples become the HCI packets that everything above expects. CVSD only.
 */

int pd2502_bt_voice_start(void);
void pd2502_bt_voice_stop(void);
bool pd2502_bt_voice_read(s16 *buf, unsigned int n);
void pd2502_bt_voice_write(const s16 *buf, unsigned int n);

static typeof(pd2502_bt_voice_start) *voice_start;
static typeof(pd2502_bt_voice_stop) *voice_stop;
static typeof(pd2502_bt_voice_read) *voice_read;
static typeof(pd2502_bt_voice_write) *voice_write;
static DEFINE_MUTEX(voice_mutex);

static void voice_put(void)
{
	if (voice_start)
		symbol_put(pd2502_bt_voice_start);
	if (voice_stop)
		symbol_put(pd2502_bt_voice_stop);
	if (voice_read)
		symbol_put(pd2502_bt_voice_read);
	if (voice_write)
		symbol_put(pd2502_bt_voice_write);
	voice_start = NULL;
	voice_stop = NULL;
	voice_read = NULL;
	voice_write = NULL;
}

static bool voice_agc = true;
module_param(voice_agc, bool, 0644);
MODULE_PARM_DESC(voice_agc, "raise the level of quiet headset microphones");

/*
 * Headset microphones can arrive 40 dB below full scale: automatic gain. Follows the
 * peak level, at once when it gets louder and over about 2 s when it gets quieter.
 * Works one packet late, so the gain is already down when a loud packet begins and
 * never has to jump.
 */
#define VOICE_TARGET	12000		/* peak level aimed for */
#define VOICE_MIN_LEVEL	400		/* limits the gain to 30, 30 dB */
#define VOICE_MUTE	90		/* packets: the decoder starts with a loud burst */

static void bt_voice_gain(s16 *buf)
{
	s16 next[VOICE_SAMPLES];
	int i, gain, peak = 0;

	if (bt.voice_rx < VOICE_MUTE)
		memset(buf, 0, sizeof(next));
	memcpy(next, buf, sizeof(next));
	for (i = 0; i < VOICE_SAMPLES; i++)
		peak = max(peak, abs((int)next[i]));
	bt.voice_level -= bt.voice_level / 256;
	bt.voice_level = max3(bt.voice_level, peak << 8, VOICE_MIN_LEVEL << 8);
	gain = max((VOICE_TARGET << 16) / bt.voice_level, 256);	/* 8.8 fixed point */
	if (!voice_agc)
		gain = 256;
	for (i = 0; i < VOICE_SAMPLES; i++) {
		int g = bt.voice_gain + (gain - bt.voice_gain) * i / VOICE_SAMPLES;

		buf[i] = clamp(bt.voice_held[i] * g / 256, S16_MIN, S16_MAX);
	}
	memcpy(bt.voice_held, next, sizeof(next));
	bt.voice_gain = gain;
}

static enum hrtimer_restart bt_voice_timer(struct hrtimer *t)
{
	s16 buf[VOICE_SAMPLES];
	struct sk_buff *skb;

	while (voice_read(buf, VOICE_SAMPLES)) {
		bt_voice_gain(buf);
		skb = bt_skb_alloc(HCI_SCO_HDR_SIZE + sizeof(buf), GFP_ATOMIC);
		if (!skb)
			break;
		hci_skb_pkt_type(skb) = HCI_SCODATA_PKT;
		put_unaligned_le16(bt.voice_handle, skb_put(skb, 2));
		skb_put_u8(skb, sizeof(buf));
		skb_put_data(skb, buf, sizeof(buf));
		bt.voice_rx++;
		skb_queue_tail(&bt.rxq, skb);
		queue_work(system_highpri_wq, &bt.rx_work);
	}
	hrtimer_forward_now(t, us_to_ktime(2500));
	return HRTIMER_RESTART;
}

static void bt_voice_stop(void)
{
	mutex_lock(&voice_mutex);
	if (bt.voice) {
		bt.voice = false;
		hrtimer_cancel(&bt.voice_timer);
		voice_stop();
		voice_put();
		bt_dev_info(bt.hdev, "call audio off, %lu packets in, %lu out", bt.voice_rx,
			    bt.voice_tx);
	}
	mutex_unlock(&voice_mutex);
}

static void bt_voice_begin(u16 handle, u8 air_mode)
{
	int ret = -ENODEV;

	bt_voice_stop();
	if (air_mode != 0x02) {
		bt_dev_warn(bt.hdev, "no audio for air mode %u calls, only CVSD", air_mode);
		return;
	}
	mutex_lock(&voice_mutex);
	voice_start = symbol_get(pd2502_bt_voice_start);
	voice_stop = symbol_get(pd2502_bt_voice_stop);
	voice_read = symbol_get(pd2502_bt_voice_read);
	voice_write = symbol_get(pd2502_bt_voice_write);
	if (voice_start && voice_stop && voice_read && voice_write)
		ret = voice_start();
	if (ret) {
		voice_put();
		bt_dev_err(bt.hdev, "no call audio, sound driver: %d", ret);
	} else {
		bt.voice_handle = handle;
		bt.voice_rx = 0;
		bt.voice_tx = 0;
		bt.voice_level = 0;
		bt.voice_gain = 256;
		memset(bt.voice_held, 0, sizeof(bt.voice_held));
		bt.voice = true;
		hrtimer_start(&bt.voice_timer, us_to_ktime(2500), HRTIMER_MODE_REL);
		bt_dev_info(bt.hdev, "call audio on");
	}
	mutex_unlock(&voice_mutex);
}

/* A packet for the headset: to the wire, never to the UART. */
static void bt_voice_send(struct sk_buff *skb)
{
	mutex_lock(&voice_mutex);
	if (bt.voice && skb->len > HCI_SCO_HDR_SIZE) {
		voice_write((const s16 *)(skb->data + HCI_SCO_HDR_SIZE),
			    (skb->len - HCI_SCO_HDR_SIZE) / 2);
		bt.voice_tx++;
	}
	mutex_unlock(&voice_mutex);
	kfree_skb(skb);
}

static void bt_rx_work(struct work_struct *work)
{
	struct sk_buff *skb;

	while ((skb = skb_dequeue(&bt.rxq))) {
		bt.hdev->stat.byte_rx += skb->len + 1;
		if (hci_skb_pkt_type(skb) == HCI_ACLDATA_PKT) {
			u16 handle = get_unaligned_le16(skb->data);

			/* firmware dump and firmware logs, not connections */
			if (handle == 0xfc6f || handle == 0x05ff || handle == 0x05fe) {
				if (handle == 0xfc6f && bt.crash_lines++ < 20)
					bt_dev_err(bt.hdev, "firmware crash: %.*s",
						   (int)min(skb->len - 4, 60u), skb->data + 4);
				hci_recv_diag(bt.hdev, skb);
				continue;
			}
		}
		/*
		 * LE Read All Local Supported Features: the firmware leaves out
		 * the last of the 248 feature bytes and the core refuses that.
		 */
		if (hci_skb_pkt_type(skb) == HCI_EVENT_PKT && skb->len == 254 &&
		    skb->data[0] == HCI_EV_CMD_COMPLETE &&
		    get_unaligned_le16(&skb->data[3]) == 0x2087) {
			skb_put_u8(skb, 0);
			skb->data[1]++;
		}
		if (hci_skb_pkt_type(skb) == HCI_EVENT_PKT && skb->len == 19 &&
		    skb->data[0] == HCI_EV_SYNC_CONN_COMPLETE && !skb->data[2]) {
			u16 handle = get_unaligned_le16(&skb->data[3]);
			u8 air_mode = skb->data[18];

			hci_recv_frame(bt.hdev, skb);
			bt_voice_begin(handle, air_mode);
			continue;
		}
		if (hci_skb_pkt_type(skb) == HCI_EVENT_PKT && skb->len == 6 &&
		    skb->data[0] == HCI_EV_DISCONN_COMPLETE && !skb->data[2] && bt.voice &&
		    get_unaligned_le16(&skb->data[3]) == bt.voice_handle)
			bt_voice_stop();
		hci_recv_frame(bt.hdev, skb);
	}
}

/* bt.lock held, FIFO empty */
static void bt_tx_fill(void)
{
	unsigned int room = 16;

	bt.fills++;
	while (room) {
		if (!bt.tx_skb) {
			bt.tx_skb = skb_dequeue(&bt.txq);
			if (!bt.tx_skb)
				break;
		}
		while (room && bt.tx_skb->len) {
			writel(bt.tx_skb->data[0], bt.uart + U_DATA);
			skb_pull(bt.tx_skb, 1);
			room--;
		}
		if (!bt.tx_skb->len) {
			dev_kfree_skb_irq(bt.tx_skb);
			bt.tx_skb = NULL;
		}
	}
	bt.ier = IER_RDI | IER_RLSI;
	if (bt.tx_skb || !skb_queue_empty(&bt.txq) || !room)
		bt.ier |= IER_THRI;
	writel(bt.ier, bt.uart + U_IER);
}

static irqreturn_t bt_irq(int irq, void *data)
{
	irqreturn_t ret = IRQ_NONE;
	unsigned int n;
	u32 lsr;

	spin_lock(&bt.lock);
	if (!bt.ier)			/* polled mode owns the UART */
		goto out;
	bt.irqs++;
	if (!(readl(bt.uart + U_FCR) & 1))
		ret = IRQ_HANDLED;
	for (n = 0; n < 512; n++) {
		lsr = readl(bt.uart + U_LSR);
		if (lsr & LSR_ERR) {
			bt.line_errors++;
			bt.hdev->stat.err_rx++;
		}
		if (!(lsr & LSR_DR))
			break;
		bt_rx_byte(readl(bt.uart + U_DATA));
		ret = IRQ_HANDLED;
		if (!bt.ier)		/* section request, see bt_reload_work() */
			goto out;
	}
	if ((bt.ier & IER_THRI) && (readl(bt.uart + U_LSR) & LSR_THRE)) {
		bt_tx_fill();
		ret = IRQ_HANDLED;
	}
out:
	spin_unlock(&bt.lock);
	return ret;
}

static void bt_irq_mode(bool on)
{
	unsigned long flags;

	spin_lock_irqsave(&bt.lock, flags);
	bt.irq_on = on;
	bt.ier = on ? IER_RDI | IER_RLSI : 0;
	writel(bt.ier, bt.uart + U_IER);
	kfree_skb(bt.rx_skb);
	bt.rx_skb = NULL;
	spin_unlock_irqrestore(&bt.lock, flags);
	if (!on) {
		synchronize_irq(bt.irq);
		flush_work(&bt.reload_work);
		cancel_work_sync(&bt.rx_work);
		bt_voice_stop();
		cancel_work_sync(&bt.rx_work);	/* the voice timer may have queued it */
		skb_queue_purge(&bt.rxq);
	}
}

static int bt_flush(struct hci_dev *hdev)
{
	unsigned long flags;

	skb_queue_purge(&bt.txq);
	spin_lock_irqsave(&bt.lock, flags);
	/* a half-sent packet must finish or the chip loses sync */
	spin_unlock_irqrestore(&bt.lock, flags);
	return 0;
}

static int bt_open(struct hci_dev *hdev)
{
	return bt_hub_get();
}

static int bt_close(struct hci_dev *hdev)
{
	bt_irq_mode(false);
	skb_queue_purge(&bt.txq);
	kfree_skb(bt.tx_skb);
	bt.tx_skb = NULL;
	if (idle_hub)
		bt_hub_put();
	return 0;
}

static int bt_setup(struct hci_dev *hdev)
{
	static const u8 addr_evt[] = { 0x04, 0x0e, 0x04, 0x01, 0x1a, 0xfc, 0x00 };
	static const u8 reset[] = { 0x01, 0x03, 0x0c, 0x00 };
	static const u8 reset_evt[] = { 0x04, 0x0e, 0x04, 0x01, 0x03, 0x0c, 0x00 };
	static const u8 voice_cmd[] = { 0x01, 0x72, 0xfc, 0x04, 0x49, 0x00, 0x80, 0x00 };
	static const u8 voice_evt[] = { 0x04, 0x0e, 0x04, 0x01, 0x72, 0xfc, 0x00 };
	u8 addr_cmd[10] = { 0x01, 0x1a, 0xfc, 0x06 };
	ktime_t t0 = ktime_get();
	int ret, tries;

	bt_irq_mode(false);
	/*
	 * Always from reset, like stock: the run-time section has replaced the
	 * start-up code, and powering on again without a reset crashes the firmware.
	 */
	for (tries = 1; ; tries++) {
		bt.reload_req = -1;
		ret = bt_boot();
		if (!ret)
			ret = bt_power(true);
		if (!ret)
			break;
		/* lost bytes hang the boot loader; a reset usually gets it back */
		bt_dev_err(hdev, "chip start failed (%d), try %d of %d", ret, tries, BOOT_TRIES);
		if (tries == BOOT_TRIES)
			return ret;
	}
	ret = bt_cmd("HCI reset", reset, sizeof(reset), reset_evt, sizeof(reset_evt), 2000, true);
	if (ret)
		return ret;
	if (bt.have_addr) {
		memcpy(&addr_cmd[4], &bt.addr, 6);
		ret = bt_cmd("set address", addr_cmd, sizeof(addr_cmd), addr_evt,
			     sizeof(addr_evt), 1000, true);
		if (ret)
			return ret;
	}
	/* call audio on the I2S wire, bytes as stock */
	ret = bt_cmd("voice wire", voice_cmd, sizeof(voice_cmd), voice_evt, sizeof(voice_evt),
		     1000, true);
	if (ret)
		return ret;
	/* requested while still polling; later requests are handled from the IRQ */
	if (bt.reload_req >= 0) {
		ret = bt_load_index(bt.reload_req);
		if (ret)
			return ret;
	}
	bt_irq_mode(true);
	bt_dev_info(hdev, "ready in %lld ms", ktime_ms_delta(ktime_get(), t0));
	return 0;
}

static int bt_shutdown(struct hci_dev *hdev)
{
	int ret;

	bt_irq_mode(false);
	ret = bt_power(false);
	gpiod_set_value_cansleep(bt.rst, 0);
	bt.fw_ready = false;
	return ret;
}

static int bt_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	unsigned long flags;

	switch (hci_skb_pkt_type(skb)) {
	case HCI_COMMAND_PKT:
		hdev->stat.cmd_tx++;
		break;
	case HCI_ACLDATA_PKT:
		hdev->stat.acl_tx++;
		break;
	case HCI_SCODATA_PKT:
		hdev->stat.sco_tx++;
		if (skb_linearize(skb))
			return -ENOMEM;
		bt_voice_send(skb);
		return 0;
	}
	if (skb_linearize(skb) || skb_cow_head(skb, 1))
		return -ENOMEM;
	*(u8 *)skb_push(skb, 1) = hci_skb_pkt_type(skb);
	hdev->stat.byte_tx += skb->len;

	skb_queue_tail(&bt.txq, skb);
	spin_lock_irqsave(&bt.lock, flags);
	if (bt.ier && !(bt.ier & IER_THRI)) {
		bt.ier |= IER_THRI;
		writel(bt.ier, bt.uart + U_IER);
	}
	spin_unlock_irqrestore(&bt.lock, flags);
	return 0;
}

static int state_get(char *buf, const struct kernel_param *kp)
{
	if (!bt.uart)
		return -ENODEV;
	return sysfs_emit(buf, "ier %x hw_ier %x lsr %x mcr %x irqs %lu fills %lu tx_left %d txq %u rx_len %d skipped %lu errors %lu hub %x debug %x %x %x\n",
			  bt.ier, readl(bt.uart + U_IER), readl(bt.uart + U_LSR),
			  readl(bt.uart + U_MCR), bt.irqs, bt.fills, bt.tx_skb ? bt.tx_skb->len : -1,
			  skb_queue_len(&bt.txq), bt.rx_skb ? bt.rx_skb->len : -1, bt.skipped,
			  bt.line_errors, readl(bt.hub + H_DEV0_STA), readl(bt.uart + 0x64),
			  readl(bt.uart + 0x70), readl(bt.uart + 0x98));
}
static const struct kernel_param_ops state_ops = { .get = state_get };
module_param_cb(state, &state_ops, NULL, 0400);

static int bt_register(void)
{
	struct irq_fwspec spec = { .param_count = 4,
				   .param = { GIC_SPI, 328, IRQ_TYPE_LEVEL_HIGH, 0 } };
	struct device_node *np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	struct hci_dev *hdev;
	int ret;

	if (!np)
		return -ENODEV;
	spec.fwnode = of_fwnode_handle(np);
	bt.irq = irq_create_fwspec_mapping(&spec);
	of_node_put(np);
	if (bt.irq <= 0)
		return -ENXIO;

	hdev = hci_alloc_dev();
	if (!hdev)
		return -ENOMEM;
	bt.hdev = hdev;
	hdev->bus = HCI_UART;
	hdev->manufacturer = 70;
	hdev->open = bt_open;
	hdev->close = bt_close;
	hdev->flush = bt_flush;
	hdev->setup = bt_setup;
	hdev->shutdown = bt_shutdown;
	hdev->send = bt_send;
	SET_HCIDEV_DEV(hdev, &bt.pdev->dev);
	hci_set_quirk(hdev, HCI_QUIRK_NON_PERSISTENT_SETUP);
	/* that command names HCI as the audio path and leaves the wire silent */
	hci_set_quirk(hdev, HCI_QUIRK_BROKEN_ENHANCED_SETUP_SYNC_CONN);

	ret = request_irq(bt.irq, bt_irq, 0, DRV, &bt);
	if (ret)
		goto free;
	ret = hci_register_dev(hdev);
	if (ret < 0)
		goto irq;
	return 0;
irq:
	free_irq(bt.irq, &bt);
free:
	hci_free_dev(hdev);
	bt.hdev = NULL;
	return ret;
}

static void bt_release(void)
{
	int i;

	if (bt.hdev) {
		hci_unregister_dev(bt.hdev);
		free_irq(bt.irq, &bt);
		cancel_work_sync(&bt.rx_work);
		skb_queue_purge(&bt.rxq);
		hci_free_dev(bt.hdev);
		pr_info(DRV ": %lu filler bytes, %lu line errors\n", bt.skipped, bt.line_errors);
	}
	if (!IS_ERR_OR_NULL(bt.rst)) {
		gpiod_set_value_cansleep(bt.rst, 0);
		gpiod_put(bt.rst);
	}
	if (bt.hub)
		writel(0xf, bt.hub + H_DEV0_STA_CLR);
	for (i = ARRAY_SIZE(bt.clk) - 1; i >= 0; i--) {
		if (!IS_ERR_OR_NULL(bt.clk[i])) {
			clk_disable_unprepare(bt.clk[i]);
			clk_put(bt.clk[i]);
		}
	}
	if (bt.top)
		iounmap(bt.top);
	if (bt.peri)
		iounmap(bt.peri);
	if (bt.tm1)
		iounmap(bt.tm1);
	if (bt.pio)
		iounmap(bt.pio);
	if (bt.hub)
		iounmap(bt.hub);
	if (bt.uart)
		iounmap(bt.uart);
	if (!IS_ERR_OR_NULL(bt.pdev))
		platform_device_unregister(bt.pdev);
	gpiod_remove_lookup_table(&bt_gpios);
	release_firmware(bt.fw);
	bt.fw = NULL;
}

static int __init bt_init(void)
{
	int ret = -ENODEV, i;
	u32 cg;

	if (!of_machine_is_compatible("vivo,pd2502"))
		return -ENODEV;
	switch (speed) {
	case 115200: case 921600: case 3000000: case 4000000:
		break;
	default:
		return -EINVAL;
	}
	if (bdaddr) {
		if (str2ba_strict(bdaddr, &bt.addr))
			return -EINVAL;
		bt.have_addr = true;
	}
	spin_lock_init(&bt.lock);
	skb_queue_head_init(&bt.txq);
	skb_queue_head_init(&bt.rxq);
	INIT_WORK(&bt.rx_work, bt_rx_work);
	hrtimer_setup(&bt.voice_timer, bt_voice_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	INIT_WORK(&bt.reload_work, bt_reload_work);
	bt.reload_req = -1;
	gpiod_add_lookup_table(&bt_gpios);
	bt.pdev = platform_device_register_simple(DRV, -1, NULL, 0);
	if (IS_ERR(bt.pdev)) {
		ret = PTR_ERR(bt.pdev);
		goto err;
	}
	bt.clk[0] = bt_get_clk("mediatek,mt6993-cksys_top", 180);
	bt.clk[1] = bt_get_clk("mediatek,mt6993-pericfg_ao", 7);
	bt.clk[2] = bt_get_clk("mediatek,mt6993-cksys_top", 53);
	bt.clk[3] = bt_get_clk("mediatek,mt6993-cksys_top", 54);
	for (i = 0; i < ARRAY_SIZE(bt.clk); i++) {
		if (IS_ERR(bt.clk[i])) {
			ret = PTR_ERR(bt.clk[i]);
			goto err;
		}
	}
	bt.peri = ioremap(0x16640000, 0x1000);
	if (!bt.peri)
		goto err;
	cg = readl(bt.peri + 0x18);
	if ((cg >> 19) & 3) {			/* never touch a gated hub */
		pr_err(DRV ": hub clock gated (0x%x)\n", cg);
		goto err;
	}
	ret = -ENOMEM;
	bt.uart = ioremap(0x16030000, 0x1000);
	bt.hub = ioremap(0x160a0400, 0x200);
	bt.pio = ioremap(0x1002d000, 0x1000);
	bt.tm1 = ioremap(0x13820000, 0x1000);
	bt.top = ioremap(0x1c210000, 0x1000);
	if (!bt.uart || !bt.hub || !bt.pio || !bt.tm1 || !bt.top)
		goto err;
	bt.rst = gpiod_get(&bt.pdev->dev, "rst", GPIOD_OUT_LOW);
	if (IS_ERR(bt.rst)) {
		ret = PTR_ERR(bt.rst);
		goto err;
	}
	ret = bt_register();
	if (ret)
		goto err;
	return 0;
err:
	bt_release();
	return ret;
}

static void __exit bt_exit(void)
{
	bt_release();
}

module_init(bt_init);
module_exit(bt_exit);
MODULE_FIRMWARE(FW_NAME);
MODULE_DESCRIPTION("MediaTek MT6653 Bluetooth on the vivo PD2502");
MODULE_LICENSE("GPL");
