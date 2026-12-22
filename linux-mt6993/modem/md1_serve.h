/*
 * serve=1: stay loaded after HS2 and expose the CCIF rings as /dev/md1ccci.
 * read():  [u8 queue][ccci_header + payload]; queue 0xff = MD exception;
 *          returns 0 after 500 ms idle.
 * write(): same layout; written to that queue's TX ring and doorbelled.
 * The AT channel (ttyC0) is not passed to userspace: it is the WWAN AT port
 * of mt6993_dpmaif.
 */
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>

#include "mt6993_wwan.h"

/* stock ttyC0 */
#define AT_QUEUE	5
#define AT_CH_TX	12
#define AT_CH_RX	10
#define AT_CHUNK	2048

#define RB_PKT_MAGIC	0xaabbaabbU
#define RB_PKT_FOOTER	0xccddeeffccddeeffULL
#define RB_PKT_MAX	0x4000

static int serve;
module_param(serve, int, 0444);

static void __iomem *s_ccif, *s_nc;
static bool s_up, s_excp;
static DEFINE_MUTEX(s_rx_lock);
static DEFINE_MUTEX(s_tx_lock);
static u8 s_rxbuf[RB_PKT_MAX + 1], s_txbuf[RB_PKT_MAX + 1];

static void ring_copy(void __iomem *data, u32 size, u32 pos, void *buf, u32 len, bool to_ring)
{
	u32 first = min(len, size - pos);

	if (to_ring) {
		memcpy_toio(data + pos, buf, first);
		memcpy_toio(data, buf + first, len - first);
	} else {
		memcpy_fromio(buf, data + pos, first);
		memcpy_fromio(buf + first, data, len - first);
	}
}

static void s_doorbell(int ch)
{
	int i;

	for (i = 0; i < 1000 && (readl(s_ccif + 0x004) & BIT(ch)); i++)
		usleep_range(100, 200);
	writel(BIT(ch), s_ccif + 0x004);
	wmb();
	writel(ch, s_ccif + 0x00c);
	wmb();
}

static void s_exception_poll(void)
{
	u32 rch = readl(s_ccif + 0x010);

	if (rch & 0xffff)
		writel(rch & 0xffff, s_ccif + 0x014);
	if (!(rch & BIT(16)) || s_excp)
		return;
	s_excp = true;
	pr_err("md1_hs2: MD exception, RCH=0x%x\n", rch);
	writel(BIT(16), s_ccif + 0x014);
	s_doorbell(16);
	msleep(20);
	writel(readl(s_ccif + 0x010) & 0x00ffffffU, s_ccif + 0x014);
	s_doorbell(17);
	msleep(500);
	dump_ascii_lines("EX", s_nc, 0x10800, 0x800);
}

/* returns payload length, 0 if all RX rings are empty */
static int s_pop(u8 *out)
{
	int q;

	for (q = 0; q < 16; q++) {
		void __iomem *rb = s_nc + g_rb[q].off;
		u32 r, w, size = g_rb[q].tx_len, hdr[2], step;

		/* RX ring: indices +0x08/+0x0c, length +0x10 */
		size = readl(rb + 0x10);
		r = readl(rb + 0x08);
		w = readl(rb + 0x0c);
		if (!size || r == w || r >= size || w >= size)
			continue;
		ring_copy(rb + 0x20, size, r, hdr, 8, false);
		if (hdr[0] != RB_PKT_MAGIC || hdr[1] > RB_PKT_MAX) {
			pr_err("md1_hs2: RB[%d] bad packet %08x %u at %u\n", q, hdr[0], hdr[1], r);
			writel(w, rb + 0x08);
			continue;
		}
		out[0] = q;
		ring_copy(rb + 0x20, size, (r + 8) % size, out + 1, hdr[1], false);
		step = 16 + ALIGN(hdr[1], 8);
		wmb();
		writel((r + step) % size, rb + 0x08);
		return hdr[1];
	}
	return 0;
}

static ssize_t s_read(struct file *f, char __user *buf, size_t count, loff_t *off)
{
	ssize_t ret = 0;
	int i, len;

	mutex_lock(&s_rx_lock);
	for (i = 0; i < 500 && !signal_pending(current); i++) {
		bool was = s_excp;

		s_exception_poll();
		if (s_excp && !was) {
			s_rxbuf[0] = 0xff;
			len = 0;
		} else {
			len = s_pop(s_rxbuf);
			if (!len) {
				usleep_range(1000, 1500);
				continue;
			}
			if (len >= 16 && s_rxbuf[0] == AT_QUEUE &&
			    (get_unaligned_le32(s_rxbuf + 9) & 0xffff) == AT_CH_RX) {
				mt6993_wwan_at_rx(s_rxbuf + 17, len - 16);
				i = 0;
				continue;
			}
		}
		ret = min_t(size_t, count, len + 1);
		if (copy_to_user(buf, s_rxbuf, ret))
			ret = -EFAULT;
		break;
	}
	mutex_unlock(&s_rx_lock);
	return ret;
}

/* caller holds s_tx_lock */
static int s_send(int q, const void *pkt, u32 len)
{
	u32 rl, size, r, w, step, hdr[2];
	u64 footer = RB_PKT_FOOTER;
	void __iomem *rb, *data;

	step = 16 + ALIGN(len, 8);
	if (q >= 16 || !g_rb[q].tx_len)
		return -EINVAL;
	rb = s_nc + g_rb[q].off;
	rl = readl(rb + 0x10);
	size = readl(rb + 0x1c);
	r = readl(rb + 0x14);
	w = readl(rb + 0x18);
	if (!size || (r + size - w - 1) % size < step)
		return -EAGAIN;
	data = rb + 0x20 + rl;
	hdr[0] = RB_PKT_MAGIC;
	hdr[1] = len;
	ring_copy(data, size, w, hdr, 8, true);
	ring_copy(data, size, (w + 8) % size, (void *)pkt, len, true);
	ring_copy(data, size, (w + 8 + ALIGN(len, 8)) % size, &footer, 8, true);
	wmb();
	writel((w + step) % size, rb + 0x18);
	wmb();
	s_doorbell(q);
	return 0;
}

static ssize_t s_write(struct file *f, const char __user *buf, size_t count, loff_t *off)
{
	ssize_t ret = count;
	int err;

	if (count < 17 || count > sizeof(s_txbuf))
		return -EINVAL;
	mutex_lock(&s_tx_lock);
	if (copy_from_user(s_txbuf, buf, count)) {
		ret = -EFAULT;
	} else {
		err = s_send(s_txbuf[0], s_txbuf + 1, count - 1);
		if (err)
			ret = err;
	}
	mutex_unlock(&s_tx_lock);
	return ret;
}

static int s_at_tx(const void *buf, size_t len, void *ctx)
{
	static u8 pkt[16 + AT_CHUNK];
	static u32 seq;		/* MD asserts on a gap, so this survives reopen */
	__le32 *h = (__le32 *)pkt;
	int err = 0;

	mutex_lock(&s_tx_lock);
	while (len) {
		u32 n = min_t(size_t, len, AT_CHUNK);

		h[0] = 0;
		h[1] = cpu_to_le32(16 + n);
		h[2] = cpu_to_le32(AT_CH_TX | (0x8000 | (seq & 0x7fff)) << 16);
		h[3] = 0;
		memcpy(pkt + 16, buf, n);
		err = s_send(AT_QUEUE, pkt, 16 + n);
		if (err)
			break;
		seq++;
		buf += n;
		len -= n;
	}
	mutex_unlock(&s_tx_lock);
	return err;
}

/* non-cached AP/MD smem, e.g. the DRDI window at user 41 (+0x128000) */
static int s_mmap(struct file *f, struct vm_area_struct *vma)
{
	unsigned long off = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long len = vma->vm_end - vma->vm_start;

	if (off >= g_nc_smem_size || len > g_nc_smem_size - off)
		return -EINVAL;
	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	return remap_pfn_range(vma, vma->vm_start, (g_nc_smem_base + off) >> PAGE_SHIFT,
			       len, vma->vm_page_prot);
}

static const struct file_operations s_fops = {
	.owner = THIS_MODULE,
	.read = s_read,
	.write = s_write,
	.mmap = s_mmap,
};

static struct miscdevice s_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "md1ccci",
	.fops = &s_fops,
	.mode = 0600,
};

static int serve_start(void __iomem *ccif, void __iomem *nc)
{
	int ret;

	s_ccif = ccif;
	s_nc = nc;
	ret = misc_register(&s_misc);
	s_up = !ret;
	pr_info("md1_hs2: serving /dev/md1ccci ret=%d\n", ret);
	if (!ret && mt6993_wwan_at_attach(s_at_tx, NULL))
		pr_warn("md1_hs2: no WWAN AT port\n");
	return ret;
}
