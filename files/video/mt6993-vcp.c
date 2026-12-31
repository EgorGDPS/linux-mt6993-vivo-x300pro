// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 video helper processor (VCP): memory unit, start, messages.
 *
 * The bootloader leaves the firmware in memory (0xbe800000) and SRAM. We switch on the multimedia SMMU (every stream passes
 * straight through, only those of VCP and the codec go through a table of ours), let the secure firmware switch its half on,
 * and let both cores go, once per boot: the module stays loaded. Numbers and order: Android's vcp_v2.ko, README.md.
 */
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/genalloc.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/kfifo.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/vmalloc.h>
#include "vcp.h"

#define SMMU		0x30800000
#define SMMU_WRAP	0x309f0000
#define SRAM		0x31800000
#define MBOX		0x31b80000		/* box n is at + n * 0x10000 */
#define SMC_SMMU	0xc2000514
#define SMC_VCP		0xc200052c

#define FW_IOVA		0x106c00000ULL
#define FW_PA		0xbe800000ULL
#define FW_SIZE		0xe00000ULL
#define POOL_IOVA	0x140000000ULL		/* VCP maps 0x140000000-0x1bfffffff for shared memory */
#define SHM_IOVA	0x1bfc00000ULL
#define GRAIN		SZ_64K
#define GUARD		SZ_64K			/* behind each piece: one page of scrap, over and over; codecs read a bit too far */
#define BLK		SZ_2M

#define NSTE		256
#define QSHIFT		8
#define WORDS		18			/* {receiver, length, 64 bytes} */

/* mailbox 0: the decoder; mailbox 1: the encoder. A message lies at bit * 8. */
static const struct { u8 out, in; u16 irq; } ch[2] = { { 0, 9, 0x231 }, { 5, 20, 0x232 } };

static int go = 2;
module_param(go, int, 0444);
MODULE_PARM_DESC(go, "0: only check, 1: memory unit and core 1, 2: all (default)");
static bool irq_on = true;
module_param_named(irq, irq_on, bool, 0444);
static unsigned int polls, irqs, msgs_in, msgs_out;
module_param(polls, uint, 0444);
module_param(irqs, uint, 0444);
module_param(msgs_in, uint, 0444);
module_param(msgs_out, uint, 0444);

static const u8 sids[] = { 0xa0, 0xa1, 0xa2, 0xa3, 0xb0, 0xb1, 0xdd, 0xde, 0xdf };

static struct platform_device *pdev;
static void __iomem *r, *box[2], *core[2];
static u64 *ste, *l1, *cmdq, *evtq, *l2[512];
static u64 **l3[512];
static dma_addr_t ste_pa, l1_pa, cmdq_pa, evtq_pa, scrap_pa, shm_pa;
static void *shm, *scrap;
static u32 prod;
static bool on;
static DEFINE_MUTEX(smmu_lock);
static struct gen_pool *pool;

struct in_msg { u32 w[WORDS]; };
static DEFINE_KFIFO(fifo, struct in_msg, 64);
static DEFINE_SPINLOCK(in_lock);
static DECLARE_WAIT_QUEUE_HEAD(in_wq);
static DEFINE_MUTEX(out_lock);
static DEFINE_MUTEX(rx_lock);
static void (*rx_fn)(void *, u32, void *, u32);
static void *rx_priv;
static atomic_t busy = ATOMIC_INIT(0);
static struct task_struct *thread;
static int virq[2];

struct vcp_map {
	struct kref ref;
	u64 iova;
	size_t len, area;
	struct sg_table own;		/* vcp_alloc */
	bool owned;
	void *va;
};


/* ---- memory unit: stage 2, 39 bits, 4 KB pages; tables uncached, the unit is not to be trusted with caches ---- */

static u64 *table(size_t size, dma_addr_t *pa)
{
	return dma_alloc_coherent(&pdev->dev, size, pa, GFP_KERNEL | __GFP_ZERO);
}

static u64 *l2_entry(u64 iova, u64 **l3_table)
{
	int i = iova >> 30, k = (iova >> 21) & 511;
	dma_addr_t pa;

	if (i >= 512)
		return NULL;
	if (!l2[i]) {
		l3[i] = l3[i] ?: kcalloc(512, sizeof(u64 *), GFP_KERNEL);
		if (!l3[i])
			return NULL;
		l2[i] = table(PAGE_SIZE, &pa);
		if (!l2[i])
			return NULL;
		dma_wmb();
		WRITE_ONCE(l1[i], pa | 3);
	}
	*l3_table = l3[i][k];
	return &l2[i][k];
}

/* access flag, inner shareable, read and write, normal write-back */
#define ATTR	(BIT_ULL(10) | 3 << 8 | 3 << 6 | 0xf << 2)

static int map_page(u64 iova, u64 pa)
{
	dma_addr_t table_pa;
	u64 *t, *e = l2_entry(iova, &t);

	if (!e)
		return -ENOMEM;
	if (!t) {
		if (*e)
			return -EEXIST;		/* a block */
		t = table(PAGE_SIZE, &table_pa);
		if (!t)
			return -ENOMEM;
		l3[iova >> 30][(iova >> 21) & 511] = t;
		dma_wmb();
		WRITE_ONCE(*e, table_pa | 3);
	}
	e = &t[(iova >> 12) & 511];
	if (*e)
		return -EEXIST;
	WRITE_ONCE(*e, pa | ATTR | 3);
	return 0;
}

static int map_block(u64 iova, u64 pa)
{
	u64 *t, *e = l2_entry(iova, &t);

	if (!e)
		return -ENOMEM;
	if (*e || t)
		return -EEXIST;
	WRITE_ONCE(*e, pa | ATTR | 1);
	return 0;
}

static void unmap(u64 iova, size_t len)
{
	u64 a, *t;

	for (a = iova; a < iova + len; a += SZ_4K) {
		if (!l3[a >> 30])
			continue;
		t = l3[a >> 30][(a >> 21) & 511];
		if (t)
			WRITE_ONCE(t[(a >> 12) & 511], 0);
	}
}

static int cmd(u64 a, u64 b)
{
	u32 v, at = prod & ((1 << QSHIFT) - 1);

	if (!r)
		return 0;
	cmdq[at * 2] = a;
	cmdq[at * 2 + 1] = b;
	prod = (prod + 1) & ((2 << QSHIFT) - 1);
	dma_wmb();
	writel(prod, r + 0x98);
	return readl_poll_timeout(r + 0x9c, v, (v & 0xfffff) == prod, 5, 100000);
}

static int forget_translations(void)
{
	int ret;

	if (!on)
		return 0;
	dma_wmb();
	ret = cmd(0x30, 0) ?: cmd(0x46, 0);
	if (ret)
		dev_err(&pdev->dev, "memory unit does not answer\n");
	return ret;
}

static void events(void)
{
	u32 p, c, n = 0;

	if (!r || !on)
		return;
	p = readl(r + 0x100a8);
	c = readl(r + 0x100ac);
	while ((p ^ c) & ((2 << QSHIFT) - 1) && n < 8) {
		u64 *e = evtq + (c & ((1 << QSHIFT) - 1)) * 4;

		dma_rmb();
		dev_warn(&pdev->dev, "memory unit event %016llx %016llx %016llx %016llx\n", e[0], e[1], e[2], e[3]);
		c = (c + 1) & ((2 << QSHIFT) - 1);
		n++;
	}
	writel(n == 8 ? p : c, r + 0x100ac);
	dev_info(&pdev->dev, "memory unit: gerror %08x/%08x, %u events\n", readl(r + 0x60), readl(r + 0x64), n);
}

/* ---- memory for clients ---- */

static struct vcp_map *map_new(struct sg_table *sgt, u64 *iova)
{
	struct vcp_map *m;
	struct scatterlist *sg;
	size_t len = 0, at = 0, k;
	int i, ret = 0;

	for_each_sgtable_dma_sg(sgt, sg, i) {
		if (!IS_ALIGNED(sg_dma_address(sg) | sg_dma_len(sg), SZ_4K) || upper_32_bits(sg_dma_address(sg)) > 0xf)
			return ERR_PTR(-EINVAL);
		len += sg_dma_len(sg);
	}
	if (!len)
		return ERR_PTR(-EINVAL);
	m = kzalloc(sizeof(*m), GFP_KERNEL);
	if (!m)
		return ERR_PTR(-ENOMEM);
	kref_init(&m->ref);
	m->len = len;
	m->area = ALIGN(len, GRAIN) + GUARD;
	m->iova = gen_pool_alloc(pool, m->area);
	if (!m->iova) {
		dev_err(&pdev->dev, "no address space for %zu bytes\n", len);
		kfree(m);
		return ERR_PTR(-ENOSPC);
	}
	mutex_lock(&smmu_lock);
	for_each_sgtable_dma_sg(sgt, sg, i)
		for (k = 0; k < sg_dma_len(sg) && !ret; k += SZ_4K, at += SZ_4K)
			ret = map_page(m->iova + at, sg_dma_address(sg) + k);
	for (; at < m->area && !ret; at += SZ_4K)
		ret = map_page(m->iova + at, scrap_pa);
	if (ret)
		unmap(m->iova, m->area);
	dma_wmb();
	forget_translations();
	mutex_unlock(&smmu_lock);
	if (ret) {
		gen_pool_free(pool, m->iova, m->area);
		kfree(m);
		return ERR_PTR(ret);
	}
	*iova = m->iova;
	return m;
}

struct vcp_map *vcp_map_sgt(struct sg_table *sgt, u64 *iova)
{
	return map_new(sgt, iova);
}
EXPORT_SYMBOL_GPL(vcp_map_sgt);

static void free_pages_of(struct sg_table *sgt)
{
	struct scatterlist *sg;
	int i;

	for_each_sgtable_sg(sgt, sg, i)
		if (sg_page(sg))
			__free_pages(sg_page(sg), get_order(sg->length));
	sg_free_table(sgt);
}

struct vcp_map *vcp_alloc(size_t len, u64 *iova)
{
	struct sg_table sgt;
	struct scatterlist *sg;
	struct page **p;
	u8 *o;
	size_t left = PAGE_ALIGN(len);
	unsigned int n = 0, i, order;
	struct vcp_map *m = ERR_PTR(-ENOMEM);

	if (!len || len > SZ_512M)
		return ERR_PTR(-EINVAL);
	p = kvmalloc_array(left >> PAGE_SHIFT, sizeof(*p), GFP_KERNEL);
	o = kvmalloc(left >> PAGE_SHIFT, GFP_KERNEL);
	if (!p || !o)
		goto out;
	while (left) {
		for (order = min(ilog2(left) - PAGE_SHIFT, 9); ; order--) {
			p[n] = alloc_pages(GFP_KERNEL | __GFP_ZERO | __GFP_NOWARN | (order ? __GFP_NORETRY : 0), order);
			if (p[n] || !order)
				break;
		}
		if (!p[n])
			goto fail;
		o[n++] = order;
		left -= PAGE_SIZE << order;
	}
	if (sg_alloc_table(&sgt, n, GFP_KERNEL))
		goto fail;
	for_each_sgtable_sg(&sgt, sg, i)
		sg_set_page(sg, p[i], PAGE_SIZE << o[i], 0);
	if (dma_map_sgtable(&pdev->dev, &sgt, DMA_BIDIRECTIONAL, 0)) {
		sg_free_table(&sgt);
		goto fail;
	}
	m = map_new(&sgt, iova);
	if (IS_ERR(m)) {
		dma_unmap_sgtable(&pdev->dev, &sgt, DMA_BIDIRECTIONAL, 0);
		free_pages_of(&sgt);
		goto out;
	}
	m->own = sgt;
	m->owned = true;
	goto out;
fail:
	while (n--)
		__free_pages(p[n], o[n]);
out:
	kvfree(p);
	kvfree(o);
	return m;
}
EXPORT_SYMBOL_GPL(vcp_alloc);

const void *vcp_vmap(struct vcp_map *m)
{
	int n = m->len >> PAGE_SHIFT, i = 0, k;
	struct scatterlist *sg;
	struct page **p;

	if (m->va || !m->owned)
		return m->va;
	p = kvmalloc_array(n, sizeof(*p), GFP_KERNEL);
	if (!p)
		return NULL;
	for_each_sgtable_sg(&m->own, sg, k)
		for (int o = 0; o < sg->length >> PAGE_SHIFT && i < n; o++)
			p[i++] = sg_page(sg) + o;
	m->va = i == n ? vmap(p, n, VM_MAP, PAGE_KERNEL_RO) : NULL;
	kvfree(p);
	return m->va;
}
EXPORT_SYMBOL_GPL(vcp_vmap);

void vcp_sync_cpu(struct vcp_map *m)
{
	if (m->owned)
		dma_sync_sgtable_for_cpu(&pdev->dev, &m->own, DMA_BIDIRECTIONAL);
}
EXPORT_SYMBOL_GPL(vcp_sync_cpu);

void vcp_map_get(struct vcp_map *m)
{
	kref_get(&m->ref);
}
EXPORT_SYMBOL_GPL(vcp_map_get);

static void map_free(struct kref *ref)
{
	struct vcp_map *m = container_of(ref, struct vcp_map, ref);
	int ret;

	mutex_lock(&smmu_lock);
	unmap(m->iova, m->area);
	ret = forget_translations();
	mutex_unlock(&smmu_lock);
	vunmap(m->va);
	m->va = NULL;
	if (ret)
		return;			/* the unit may still use it: better lost than overwritten */
	gen_pool_free(pool, m->iova, m->area);
	if (m->owned) {
		dma_unmap_sgtable(&pdev->dev, &m->own, DMA_BIDIRECTIONAL, 0);
		free_pages_of(&m->own);
	}
	kfree(m);
}

void vcp_map_put(struct vcp_map *m)
{
	if (!IS_ERR_OR_NULL(m))
		kref_put(&m->ref, map_free);
}
EXPORT_SYMBOL_GPL(vcp_map_put);

void *vcp_shm(u32 offset) { return shm + offset; }
EXPORT_SYMBOL_GPL(vcp_shm);
u64 vcp_shm_iova(void) { return SHM_IOVA; }
EXPORT_SYMBOL_GPL(vcp_shm_iova);

/* ---- messages ---- */

int vcp_send(u32 to, const void *msg, u32 len)
{
	u32 w[WORDS] = { to, len }, v;
	int i, c = to == VCP_VENC, ret = 0;

	if (len > VCP_MSG_MAX)
		return -EINVAL;
	memcpy(w + 2, msg, len);
	mutex_lock(&out_lock);
	msgs_out++;
	/* the one before has to be fetched first */
	ret = readl_poll_timeout(box[c] + 0x100, v, !(v & BIT(ch[c].out)), 10, 100000);
	if (!ret) {
		for (i = 0; i < DIV_ROUND_UP(len, 4) + 2; i++)
			writel(w[i], box[c] + ch[c].out * 8 + i * 4);
		wmb();
		writel(BIT(ch[c].out), box[c] + 0x100);
	}
	mutex_unlock(&out_lock);
	if (ret)
		dev_err(&pdev->dev, "VCP does not take messages\n");
	return ret;
}
EXPORT_SYMBOL_GPL(vcp_send);

/*
 * The firmware's clock service (1) and bandwidth service (2) do nothing before they know their shared page;
 * without them the codecs run, but at a fraction of their speed: memory path at 130 MHz, ports with one access at a time.
 * {function 0 = init, 0, address >> 32 (clock: byte 3, bandwidth: byte 2), address}, 8 bytes without a header, both through mailbox 1.
 */
#define MMQOS_STATE	0x53f42d	/* mmqos-state of the phone's device tree */

static int services, want_services = 3;
module_param_named(start_services, want_services, int, 0444);
MODULE_PARM_DESC(start_services, "of the firmware: 1 clock, 2 bandwidth (default 3: both)");

static int hello(int which)
{
	static const struct { u8 bit; u32 at; } s[2] = { { 14, SHM_MMDVFS }, { 0, SHM_MMQOS } };
	u64 at = SHM_IOVA + s[which].at;
	int ret = 0;
	u8 __iomem *page = shm + s[which].at;
	u32 v;

	mutex_lock(&out_lock);
	if (which) {
		writel(MMQOS_STATE, page + 4);
		writel(0, page + 0x10);
		writel(1, page + 0xc);
	}
	ret = readl_poll_timeout(box[1] + 0x100, v, !(v & BIT(s[which].bit)), 10, 100000);
	if (!ret) {
		writel((u32)(at >> 32) << (which ? 16 : 24), box[1] + s[which].bit * 8);
		writel((u32)at, box[1] + s[which].bit * 8 + 4);
		wmb();
		writel(BIT(s[which].bit), box[1] + 0x100);
		ret = readl_poll_timeout(box[1] + 0x100, v, !(v & BIT(s[which].bit)), 10, 100000);
		if (!ret && which)			/* this one says when it is done */
			ret = readl_poll_timeout(page + 0x10, v, v & 1, 100, 500000);
	}
	mutex_unlock(&out_lock);
	dev_info(&pdev->dev, "%s service: %d (%llx)\n", which ? "bandwidth" : "clock", ret, at);
	return ret;
}

/* once, right after the cores have started; the codecs work without them too */
static void start_services(void)
{
	int i;

	for (i = 0; i < 2; i++)
		if ((want_services & BIT(i)) && !hello(i))
			services |= BIT(i);
}
module_param(services, int, 0444);
MODULE_PARM_DESC(services, "which of them run");

/* takes a waiting message off the mailbox; called by the interrupt and by the thread */
static bool fetch(void)
{
	struct in_msg m;
	unsigned long flags;
	bool got = false;
	static int turn;
	u32 st;
	int i, c, k;

	spin_lock_irqsave(&in_lock, flags);
	for (k = 0; k < 2 && !got; k++) {
	c = turn = !turn;			/* neither may starve the other */
	st = readl(box[c] + 0x10c);
	if (st & BIT(ch[c].in)) {
		if (kfifo_is_full(&fifo)) {
			spin_unlock_irqrestore(&in_lock, flags);
			return false;		/* stays there for the thread */
		}
		for (i = 0; i < WORDS; i++)
			m.w[i] = readl(box[c] + ch[c].in * 8 + i * 4);
		got = true;
	}
	if (st)
		writel(st, box[c] + 0x10c);
	}
	if (got) {
		kfifo_put(&fifo, m);
		msgs_in++;
	}
	spin_unlock_irqrestore(&in_lock, flags);
	return got;
}

static irqreturn_t mbox_irq(int irq, void *p)
{
	irqs++;
	if (fetch()) {
		wake_up(&in_wq);
		return IRQ_HANDLED;
	}
	if (!kfifo_is_full(&fifo))
		return IRQ_NONE;
	disable_irq_nosync(irq);			/* the thread goes on by polling */
	WRITE_ONCE(irq_on, false);
	return IRQ_HANDLED;
}

static int rx_thread(void *p)
{
	struct in_msg m;

	while (!kthread_should_stop()) {
		if (!kfifo_get(&fifo, &m)) {
			if (fetch()) {
				polls++;
				continue;
			}
			/* until the first interrupt has come: by polling */
			if (atomic_read(&busy) && !(READ_ONCE(irq_on) && msgs_in > polls))
				usleep_range(50, 100);
			else
				wait_event_timeout(in_wq, !kfifo_is_empty(&fifo) || kthread_should_stop(), irq_on && msgs_in > polls ? HZ : HZ / 100);
			continue;
		}
		mutex_lock(&rx_lock);
		if (rx_fn)
			rx_fn(rx_priv, m.w[0], m.w + 2, min(m.w[1], (u32)VCP_MSG_MAX));
		else
			dev_info(&pdev->dev, "message %x for nobody\n", m.w[2]);
		mutex_unlock(&rx_lock);
	}
	return 0;
}

void vcp_busy(bool b)
{
	if (b) {
		atomic_inc(&busy);
		wake_up(&in_wq);
	} else {
		atomic_dec(&busy);
	}
}
EXPORT_SYMBOL_GPL(vcp_busy);

int vcp_register(void (*rx)(void *, u32, void *, u32), void *priv)
{
	int ret = -EBUSY;

	mutex_lock(&rx_lock);
	if (!rx_fn && thread) {
		rx_priv = priv;
		rx_fn = rx;
		ret = 0;
	}
	mutex_unlock(&rx_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(vcp_register);

void vcp_unregister(void)
{
	mutex_lock(&rx_lock);
	rx_fn = NULL;
	mutex_unlock(&rx_lock);
}
EXPORT_SYMBOL_GPL(vcp_unregister);

void vcp_dump(const char *why)
{
	int i;

	dev_warn(&pdev->dev, "%s: %u messages out, %u in, %u by polling, %u interrupts\n", why, msgs_out, msgs_in, polls, irqs);
	for (i = 0; i < 2 && core[i]; i++)
		dev_warn(&pdev->dev, "core%d reset %08x status %08x wdt %08x pc %08x lr %08x sp %08x\n", i, readl(core[i]),
			 readl(core[i] + 0x70), readl(core[i] + 0x30), readl(core[i] + 0x80), readl(core[i] + 0x84),
			 readl(core[i] + 0x88));
	events();
}
EXPORT_SYMBOL_GPL(vcp_dump);

/* ---- start ---- */

static u32 rd(phys_addr_t at)
{
	void __iomem *p = ioremap(at, 4);
	u32 v = p ? readl(p) : 0;

	if (p)
		iounmap(p);
	return v;
}

static unsigned long smc(u32 fn, u32 a, u32 b)
{
	struct arm_smccc_res res;

	arm_smccc_smc(fn, a, b, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static void change(void __iomem *at, u32 clear, u32 set)
{
	writel((readl(at) & ~clear) | set, at);
}

/* what mtk_smmu_hw_init does for this unit; without it the secure firmware's queue reads garbage and never ends */
static int wrapper(void __iomem *w)
{
	if (readl(w) || readl(w + 0x204) != 0x02810000)
		return -EBUSY;
	smc(SMC_SMMU, 0x800 | 0xc, 0);
	change(w, 0, 0x4); change(w, 0, 0x800); change(w, 0, 0x1c0000); change(w, 0, 0x1);
	change(w + 0x204, 0x1f0, 0xe0); change(w + 0x204, 0, 0x2);
	change(w + 0x228, 0x7f, 8);
	change(w + 0x200, 0xf, 5);
	change(w, 0x2400, 0x2400);
	return readl(w) == 0x1c2c05 && readl(w + 0x204) == 0x28100e2 ? 0 : -EIO;
}

static int wait_ack(u32 want)
{
	u32 v;

	writel(want, r + 0x20);
	return readl_poll_timeout(r + 0x24, v, v == want, 10, 100000);
}

static int smmu_on(void)
{
	int ret;

	writel(0x820, r + 0x28);			/* tables and queues: outer shareable, not cached */
	writel(readl(r + 0x2c) | 2, r + 0x2c);		/* record streams outside of the table */
	writeq(ste_pa | BIT_ULL(62), r + 0x80);
	writel(8, r + 0x88);				/* linear, 256 entries */
	writeq(cmdq_pa | BIT_ULL(62) | QSHIFT, r + 0x90);
	writel(0, r + 0x98); writel(0, r + 0x9c);
	ret = wait_ack(8) ?: cmd(0x04, 31) ?: cmd(0x30, 0) ?: cmd(0x46, 0);
	if (ret)
		goto off;
	writeq(evtq_pa | BIT_ULL(62) | QSHIFT, r + 0xa0);
	writel(0, r + 0x100a8); writel(0, r + 0x100ac);
	ret = wait_ack(0xc) ?: wait_ack(0xd);
	if (!ret)
		return 0;
off:
	writel(0, r + 0x20);
	return ret;
}

/* true when mailbox `want` (0-4) has spoken */
static bool listen(int want, int ms)
{
	void __iomem *b = ioremap(MBOX + want * 0x10000, 0x200);
	u32 st = 0;
	bool ok;

	if (!b)
		return false;
	ok = !readl_poll_timeout(b + 0x10c, st, st, 100, ms * 1000);
	if (ok) {
		writel(st, b + 0x10c);
		msleep(50);
	}
	iounmap(b);
	return ok;
}

static bool release(int c)
{
	u64 log = SHM_IOVA + (c ? 0x8d000 : 0x14d000);
	unsigned long ret;
	bool ok;

	writel((u32)SHM_IOVA | (u32)(SHM_IOVA >> 32), core[c] + 0x44);
	writel(0x20e000, core[c] + 0x48);
	writel((u32)log | (u32)(log >> 32), core[c] + 0x4c);
	ret = smc(SMC_VCP, c ? 6 : 3, 1);
	ok = listen(c ? 4 : 2, 1000);
	dev_info(&pdev->dev, "core%d let go (%lx): %s\n", c, ret, ok ? "answers" : "SILENT, stopped");
	if (!ok) {
		vcp_dump("silent core");
		smc(SMC_VCP, c ? 5 : 2, 1);	/* it runs wild otherwise */
	}
	return ok;
}

static int hw_check(void)
{
	void __iomem *sram;
	u32 clocks = rd(0x10040270), power = rd(0x1c00d04c);
	bool ok;

	/* its power domain, its clock (mm_mmup_sel, status bit 31), the memory unit's clock (mm_mminfra_sel, bit 29) */
	if (!(power & BIT(31)) || !(clocks & BIT(31)) || !(clocks & BIT(29))) {
		dev_info(&pdev->dev, "switched off (%08x %08x), not touched\n", power, clocks);
		return -ENODEV;
	}
	sram = ioremap(SRAM, 0x38000);
	core[0] = ioremap(0x31a0a000, 0x200);
	core[1] = ioremap(0x31a0d000, 0x200);
	r = ioremap(SMMU, 0x20000);
	box[0] = ioremap(MBOX, 0x200);
	box[1] = ioremap(MBOX + 0x10000, 0x200);
	if (!sram || !core[0] || !core[1] || !r || !box[0] || !box[1])
		return -ENOMEM;
	/* the bootloader's firmware as known, cores that have not run yet, memory unit off */
	ok = readl(sram + 4) == 0x06c00001 && readl(sram + 0x48) == FW_PA && readl(sram + 0x37004) == 0x06c37001 &&
	     readl(sram + 0x37048) == FW_PA + 0x37000 && !readl(core[0] + 0x80) && !readl(core[1] + 0x80) &&
	     !readl(core[0] + 0x88) && !readl(core[1] + 0x88) && !readl(r + 0x20) && !(readl(r + 0x44) & BIT(20)) &&
	     (readl(r) & 0x19) == 0x19 && (readl(r + 0x14) & BIT(4));
	iounmap(sram);
	if (!ok)
		dev_info(&pdev->dev, "not a fresh VCP: restart the phone; nothing touched\n");
	return ok ? 0 : -EBUSY;
}

static int hw_start(void)
{
	void __iomem *w = ioremap(SMMU_WRAP, 0x400);
	unsigned long s;
	int ret = w ? wrapper(w) : -ENOMEM;

	if (w)
		iounmap(w);
	if (ret) {
		dev_err(&pdev->dev, "memory unit's wrapper: %d\n", ret);
		return ret;
	}
	ret = smmu_on();
	if (ret) {
		dev_err(&pdev->dev, "memory unit not on: %d\n", ret);
		return ret;
	}
	on = true;
	__module_get(THIS_MODULE);		/* from here on for the rest of this boot */
	s = smc(SMC_SMMU, 0x800, 0);
	if (s) {
		dev_err(&pdev->dev, "secure half not on (%lx)\n", s);
		return -EIO;
	}
	if (!release(1))
		return -EIO;
	if (go < 2 || !release(0))
		return -EIO;
	return 0;
}

static void hw_irq(void)
{
	struct irq_fwspec spec = { .param_count = 4, .param = { 0, 0, IRQ_TYPE_LEVEL_HIGH, 0 } };
	struct device_node *gic = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	int i;

	if (gic)
		spec.fwnode = of_fwnode_handle(gic);
	for (i = 0; i < 2 && gic && irq_on; i++) {
		spec.param[1] = ch[i].irq;
		virq[i] = irq_create_fwspec_mapping(&spec);
		if (!virq[i] || request_irq(virq[i], mbox_irq, 0, i ? "mt6993-vcp-enc" : "mt6993-vcp-dec", pdev)) {
			virq[i] = 0;
			irq_on = false;		/* one alone may stay, the thread polls */
		}
	}
	of_node_put(gic);
	if (!irq_on || !gic) {
		irq_on = false;
		dev_info(&pdev->dev, "no interrupt, by polling\n");
	}
}

static int tables(void)
{
	u64 a;
	int i, ret = 0;

	pool = gen_pool_create(ilog2(GRAIN), -1);
	ste = table(NSTE * 64, &ste_pa);
	l1 = table(PAGE_SIZE, &l1_pa);
	cmdq = table(16 << QSHIFT, &cmdq_pa);
	evtq = table(32 << QSHIFT, &evtq_pa);
	scrap = table(PAGE_SIZE, &scrap_pa);
	shm = table(SHM_SIZE, &shm_pa);
	if (!pool || !ste || !l1 || !cmdq || !evtq || !scrap || !shm)
		return -ENOMEM;
	ret = gen_pool_add(pool, POOL_IOVA, SHM_IOVA - POOL_IOVA, -1);
	for (a = 0; a < FW_SIZE && !ret; a += BLK)
		ret = map_block(FW_IOVA + a, FW_PA + a);
	for (a = 0; a < SHM_SIZE && !ret; a += SZ_4K)
		ret = map_page(SHM_IOVA + a, shm_pa + a);
	for (i = 0; i < NSTE; i++) {
		ste[i * 8] = 1 | 4 << 1;		/* valid, passes */
		ste[i * 8 + 1] = 1ULL << 44;		/* shareability as it comes */
	}
	for (i = 0; i < ARRAY_SIZE(sids); i++) {
		u64 *s = ste + sids[i] * 8;
		u32 ps = r ? min(readl(r + 0x14) & 7, 2u) : 1;		/* at most 40 bits */

		s[0] = 1 | 6 << 1;			/* valid, stage 2 only */
		s[2] = 1 | (u64)(25 | 1 << 6 | 2 << 12 | ps << 16) << 32 | BIT_ULL(51) | BIT_ULL(58);
		s[3] = l1_pa;
	}
	dma_wmb();
	return ret;
}

static void release_all(void)			/* only before anything has been switched on */
{
	int i, k;

	for (i = 0; i < 512; i++) {
		for (k = 0; l2[i] && k < 512; k++)
			if (l3[i][k])
				dma_free_coherent(&pdev->dev, PAGE_SIZE, l3[i][k], l2[i][k] & ~0xfffULL);
		if (l2[i])
			dma_free_coherent(&pdev->dev, PAGE_SIZE, l2[i], l1[i] & ~0xfffULL);
		kfree(l3[i]);
	}
	if (shm)
		dma_free_coherent(&pdev->dev, SHM_SIZE, shm, shm_pa);
	if (scrap)
		dma_free_coherent(&pdev->dev, PAGE_SIZE, scrap, scrap_pa);
	if (evtq)
		dma_free_coherent(&pdev->dev, 32 << QSHIFT, evtq, evtq_pa);
	if (cmdq)
		dma_free_coherent(&pdev->dev, 16 << QSHIFT, cmdq, cmdq_pa);
	if (l1)
		dma_free_coherent(&pdev->dev, PAGE_SIZE, l1, l1_pa);
	if (ste)
		dma_free_coherent(&pdev->dev, NSTE * 64, ste, ste_pa);
	if (pool)
		gen_pool_destroy(pool);
	if (r)
		iounmap(r);
	for (i = 0; i < 2; i++)
		if (box[i])
			iounmap(box[i]);
	for (i = 0; i < 2; i++)
		if (core[i])
			iounmap(core[i]);
	platform_device_unregister(pdev);
}

static int __init vcp_init(void)
{
	int ret;

	BUILD_BUG_ON(PAGE_SIZE != SZ_4K);
	pdev = platform_device_register_simple("mt6993-vcp", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	ret = dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(36));
	dma_set_max_seg_size(&pdev->dev, UINT_MAX);
	ret = ret ?: hw_check() ?: tables();
	if (!ret && go < 1) {
		dev_info(&pdev->dev, "ready to be started\n");
		ret = -ECANCELED;
	}
	if (ret)
		goto fail;
	ret = hw_start();
	if (ret) {
		if (!on)
			goto fail;
		events();
		return 0;		/* the table is in use: stays, but nobody can register */
	}
	hw_irq();
	thread = kthread_run(rx_thread, NULL, "vcp-rx");
	if (IS_ERR(thread)) {
		thread = NULL;
		return 0;
	}
	sched_set_fifo_low(thread);
	start_services();
	events();
	dev_info(&pdev->dev, "running\n");
	return 0;
fail:
	release_all();
	return ret;
}

static void __exit vcp_exit(void) { }	/* never reached: the module holds itself */


module_init(vcp_init);
module_exit(vcp_exit);
MODULE_DESCRIPTION("MT6993 video helper processor");
MODULE_LICENSE("GPL");
