// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 SSPM bring-up: a minimal SCMI client for MediaTek's power
 * management processor, which the bootloader starts before Linux.
 *
 * Message values and the shared memory layout follow MediaTek's GPL-2.0
 * sspm v3, tinysys-scmi and mtk-mbox-mailbox drivers.
 * Copyright (C) 2020-2021 MediaTek Inc.
 */
#include <linux/arm-smccc.h>
#include <linux/clocksource.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/sched/clock.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <asm/arch_timer.h>

#define TX_SHMEM	0x1ceb0000
#define TX_BELL		0x1ceb1000
#define RX_SHMEM	0x1cec0000
#define RX_BELL		0x1cec1000
#define TIME_SHARE	0x1cee0050
#define SHARE_PHYS	0x9fbe0000	/* just above Linux's memory, kept free by the bootloader */
#define SHARE_SIZE	0x110000
#define PLT_SIZE	0x100100

#define BELL_SET	0x0
#define BELL_CLR	0x4

/* Arm SCMI shared memory */
#define CH_STATUS	0x04
#define  CH_FREE	BIT(0)
#define  CH_ERROR	BIT(1)
#define CH_FLAGS	0x10
#define CH_LEN		0x14
#define CH_HDR		0x18
#define CH_DATA		0x1c
#define CH_WORDS	21	/* the last 16 bytes hold time stamps */

#define PROTO_BASE	0x10
#define PROTO_TINYSYS	0x80
#define COMMON_SET	3
#define FID_PLT		7
#define PLT_INIT	0x504c5401
#define PLT_LOG_ENABLE	0x504c5402
#define SIP_SSPM_CONTROL 0xc200053c	/* MTK_SIP_TINYSYS_SSPM_CONTROL */
#define SIP_MD2SPM_CLEAR 1

static int stage = 1;
module_param(stage, int, 0444);
MODULE_PARM_DESC(stage, "1: only ask for versions; 2: full handshake, clock and log");

static void __iomem *tx, *txbell, *rx, *rxbell, *tshare, *share;
static DEFINE_MUTEX(tx_lock);
static struct task_struct *thread;
static struct dentry *dir;
static u16 token;
static u32 ts_ver, rx_count, last_alive;
static bool ready;

struct plt_ctrl { u32 magic, size, mem_sz, logger_ofs; };
struct log_ctrl { u32 base, size, enable, info_ofs, buff_ofs, buff_size; };
#define LOG_OFS		sizeof(struct plt_ctrl)
#define INFO_OFS	(LOG_OFS + sizeof(struct log_ctrl))
#define BUF_OFS		(INFO_OFS + 8)
#define BUF_LEN		0x100000

static void bell_done(void __iomem *bell)
{
	struct arm_smccc_res res;

	writel(1, bell + BELL_CLR);
	arm_smccc_smc(SIP_SSPM_CONTROL, SIP_MD2SPM_CLEAR, 0, 0, 0, 0, 0, 0, &res);
}

static int sspm_xfer(u8 proto, u8 msg, const u32 *in, int nin, u32 *out, int nout)
{
	u32 st, hdr, len, bell;
	int i, ret;

	mutex_lock(&tx_lock);
	ret = readl_poll_timeout(tx + CH_STATUS, st, st & CH_FREE, 100, 100000);
	if (ret)
		goto out;
	token = (token + 1) & 0x3ff;
	hdr = msg | proto << 10 | token << 18;
	writel(0, tx + CH_STATUS);
	writel(1, tx + CH_FLAGS);
	writel(4 + nin * 4, tx + CH_LEN);
	writel(hdr, tx + CH_HDR);
	for (i = 0; i < nin; i++)
		writel(in[i], tx + CH_DATA + i * 4);
	wmb();	/* message before the bell */
	writel(1, txbell + BELL_SET);

	ret = readl_poll_timeout(tx + CH_STATUS, st, st & CH_FREE, 100, 1000000);
	if (!readl_poll_timeout(txbell + BELL_CLR, bell, bell, 100, 20000))
		bell_done(txbell);
	if (ret)
		goto out;
	if ((st & CH_ERROR) || readl(tx + CH_HDR) != hdr) {
		ret = -EPROTO;
		goto out;
	}
	len = readl(tx + CH_LEN);
	if (len < 8) {
		ret = -EPROTO;
		goto out;
	}
	ret = (int)readl(tx + CH_DATA) ? -EREMOTEIO : 0;
	if (ret)
		pr_info("sspm: proto %#x msg %u answered %d\n", proto, msg, (int)readl(tx + CH_DATA));
	for (i = 0; i < nout; i++)
		out[i] = i < (len - 8) / 4 && i < CH_WORDS - 1 ? readl(tx + CH_DATA + 4 + i * 4) : 0;
out:
	mutex_unlock(&tx_lock);
	if (ret == -ETIMEDOUT)
		pr_err("sspm: no answer to proto %#x msg %u (status %#x, bell %#x/%#x)\n", proto, msg,
		       readl(tx + CH_STATUS), readl(txbell + BELL_SET), readl(txbell + BELL_CLR));
	return ret;
}

static int sspm_set(u32 fid, u32 p1, u32 p2, u32 p3)
{
	u32 m[7] = { 0, fid, p1, p2, p3 };

	return sspm_xfer(PROTO_TINYSYS, COMMON_SET, m, ARRAY_SIZE(m), NULL, 0);
}

/* Give SSPM the pair (hardware counter, kernel time), as Android does every 4000 s. */
static void sspm_time(void)
{
	bool ghz = arch_timer_get_cntfrq() == 1000000000;
	u32 ofs = ghz ? 29 : 28, max = ghz ? 3 : 7, h;
	unsigned long flags;
	u64 tick, ts;

	ts_ver = (ts_ver + 1) % (max + 1);
	h = ts_ver << ofs;
	local_irq_save(flags);
	tick = __arch_counter_get_cntvct();
	ts = local_clock();
	writel(upper_32_bits(tick) | h, tshare); mb();
	writel(lower_32_bits(tick), tshare + 4); mb();
	writel(lower_32_bits(ts), tshare + 12); mb();
	writel(upper_32_bits(ts) | h, tshare + 8); mb();
	local_irq_restore(flags);
}

static int sspm_thread(void *unused)
{
	unsigned long next_time = jiffies + 4000 * HZ, next_alive = jiffies + 10 * HZ;

	while (!kthread_should_stop()) {
		if (readl(rxbell + BELL_CLR)) {
			u32 w[5], i, hdr = readl(rx + CH_HDR), len = readl(rx + CH_LEN);

			for (i = 0; i < 5; i++)
				w[i] = readl(rx + CH_DATA + i * 4);
			if (rx_count++ < 50)
				pr_info("sspm: message hdr %#x len %u: %*ph\n", hdr, len, 20, w);
			writel(CH_FREE, rx + CH_STATUS);
			bell_done(rxbell);
		}
		if (ready && time_after(jiffies, next_time)) {
			sspm_time();
			next_time = jiffies + 4000 * HZ;
		}
		if (ready && time_after(jiffies, next_alive)) {
			u32 v;

			last_alive = sspm_xfer(PROTO_TINYSYS, 0, NULL, 0, &v, 1) ? 0 : ktime_get_seconds();
			next_alive = jiffies + 10 * HZ;
		}
		msleep_interruptible(100);
	}
	return 0;
}

static ssize_t log_read(struct file *f, char __user *u, size_t n, loff_t *pos)
{
	u32 r = readl(share + INFO_OFS), w = readl(share + INFO_OFS + 4);
	ssize_t ret;
	void *b;

	if (r >= BUF_LEN || w >= BUF_LEN)
		return -EIO;
	n = min3(n, (size_t)(w >= r ? w - r : BUF_LEN - r), (size_t)SZ_64K);
	if (!n)
		return 0;
	b = kvmalloc(n, GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	memcpy_fromio(b, share + BUF_OFS + r, n);
	ret = copy_to_user(u, b, n) ? -EFAULT : n;
	kvfree(b);
	if (ret > 0)
		writel((r + n) % BUF_LEN, share + INFO_OFS);
	return ret;
}
static const struct file_operations log_fops = { .owner = THIS_MODULE, .open = simple_open, .read = log_read };

static int sspm_start(void)
{
	int ret;

	memset_io(share, 0, BUF_OFS);
	writel(PLT_INIT, share + PLT_SIZE - 4);
	writel(PLT_INIT, share);
	writel(sizeof(struct plt_ctrl), share + 4);
	writel(PLT_SIZE, share + 8);
	writel(LOG_OFS, share + 12);
	writel(PLT_LOG_ENABLE, share + LOG_OFS);
	writel(sizeof(struct log_ctrl), share + LOG_OFS + 4);
	writel(INFO_OFS - LOG_OFS, share + LOG_OFS + 12);
	writel(BUF_OFS - LOG_OFS, share + LOG_OFS + 16);
	writel(BUF_LEN, share + LOG_OFS + 20);
	wmb();	/* layout before the message */
	if (readl(share) != PLT_INIT) {
		pr_err("sspm: shared memory is not writable (%#x)\n", readl(share));
		return -EIO;
	}
	ret = sspm_set(FID_PLT, PLT_INIT, SHARE_PHYS, PLT_SIZE);
	pr_info("sspm: platform init: %d\n", ret);
	if (ret)
		return ret;
	sspm_time();
	ret = sspm_set(FID_PLT, PLT_LOG_ENABLE, 257, 0);
	pr_info("sspm: log enable: %d\n", ret);
	if (!ret)
		writel(1, share + LOG_OFS + 8);
	debugfs_create_file("log", 0400, dir, NULL, &log_fops);
	ready = true;
	return 0;
}

static void unmap(void)
{
	iounmap(tx); iounmap(txbell); iounmap(rx); iounmap(rxbell); iounmap(tshare); iounmap(share);
}

static int __init sspm_init(void)
{
	u32 v = 0, vendor[4] = {}, tv = 0, ta = 0;
	int ret;

	if (!of_machine_is_compatible("vivo,pd2502"))
		return -ENODEV;
	tx = ioremap(TX_SHMEM, 0x80); txbell = ioremap(TX_BELL, 8);
	rx = ioremap(RX_SHMEM, 0x80); rxbell = ioremap(RX_BELL, 8);
	tshare = ioremap(TIME_SHARE, 0x30); share = ioremap_wc(SHARE_PHYS, SHARE_SIZE);
	ret = -ENOMEM;
	if (!tx || !txbell || !rx || !rxbell || !tshare || !share)
		goto fail;
	ret = sspm_xfer(PROTO_BASE, 0, NULL, 0, &v, 1);
	if (ret)
		goto fail;
	sspm_xfer(PROTO_BASE, 3, NULL, 0, vendor, 4);
	sspm_xfer(PROTO_TINYSYS, 0, NULL, 0, &tv, 1);
	sspm_xfer(PROTO_TINYSYS, 1, NULL, 0, &ta, 1);
	pr_info("sspm: alive, SCMI %u.%u, vendor %.16s, tinysys %u.%u attributes %#x\n",
		v >> 16, v & 0xffff, (char *)vendor, tv >> 16, tv & 0xffff, ta);
	dir = debugfs_create_dir("mt6993_sspm", NULL);
	debugfs_create_u32("messages", 0400, dir, &rx_count);
	debugfs_create_u32("last_alive", 0400, dir, &last_alive);
	if (stage >= 2)
		sspm_start();
	thread = kthread_run(sspm_thread, NULL, "mt6993-sspm");
	if (IS_ERR(thread)) {
		ret = PTR_ERR(thread);
		debugfs_remove_recursive(dir);
		goto fail;
	}
	/* SSPM keeps using the shared memory once it knows about it. */
	if (ready)
		__module_get(THIS_MODULE);
	return 0;
fail:
	unmap();
	return ret;
}
module_init(sspm_init);

static void __exit sspm_exit(void)
{
	kthread_stop(thread);
	debugfs_remove_recursive(dir);
	unmap();
}
module_exit(sspm_exit);

MODULE_DESCRIPTION("MT6993 SSPM client for vivo PD2502");
MODULE_LICENSE("GPL");
