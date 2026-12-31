// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 hardware video encoder and decoder. The work is done by firmware in the helper processor (mt6993-vcp.ko); this is
 * V4L2 on one side and its messages on the other. Numbers and layouts: MediaTek's GPL driver, checked against the phone's
 * modules (README.md).
 */
#include <linux/idr.h>
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/suspend.h>
#include "vcodec.h"

#define NAME0		0x1000		/* our names must not be 0 */
#define ENC_ASK		0x3000
#define ENC_ASYNC	0x5000
#define DEC_ASK		0xc000
#define DEC_ASYNC	0xe000

struct mem_op { struct vc_prefix p; u32 type, len; u64 iova, pa, va; u32 addr[2]; };
struct mem { struct list_head list; struct vcp_map *map; u64 iova; };

struct vc_dev vc;
int debug;
module_param(debug, int, 0644);
int dvfs = 1;
module_param(dvfs, int, 0644);
MODULE_PARM_DESC(dvfs, "let the firmware choose its clock from the load (default 1)");

static DEFINE_IDR(insts);
static DEFINE_MUTEX(insts_lock);
static bool vcp_dead;
/* a question before there is an instance comes under the name -1; one opening or query at a time */
static DEFINE_MUTEX(open_lock);
static struct vc_inst *opener;

static u32 pack(u64 a) { return (u32)a | (u32)(a >> 32 & 0xf); }

static void mem_alloc(struct vc_inst *in, struct mem_op *m)
{
	struct mem *n;

	m->p.status = 0;
	if (m->type == 8) {			/* the shared settings of all encoders or decoders */
		m->iova = m->pa = vcp_shm_iova() + (in->enc ? SHM_VENC : SHM_VDEC);
		m->va = (u64)(uintptr_t)vcp_shm(in->enc ? SHM_VENC : SHM_VDEC);
		m->len = in->enc ? SHM_VENC_LEN : SHM_VDEC_LEN;
		m->addr[0] = pack(vcp_shm_iova() + SHM_STRINGS + (in->enc ? 0 : 0x2000));
		m->addr[1] = pack(vcp_shm_iova() + SHM_STRINGS + (in->enc ? 0x1000 : 0x3000));
		return;
	}
	n = kzalloc(sizeof(*n), GFP_KERNEL);
	if (n) {
		n->map = vcp_alloc(m->len, &n->iova);
		if (!IS_ERR(n->map)) {
			list_add(&n->list, &in->mem);
			m->iova = m->pa = n->iova;
			m->va = (u64)(uintptr_t)n;
			dbg(2, "%llx: memory type %u, %u bytes at %llx\n", in->name, m->type, m->len, n->iova);
			return;
		}
		kfree(n);
	}
	pr_err("mt6993-vcodec: no memory of type %u, %u bytes\n", m->type, m->len);
	m->iova = m->pa = m->va = 0;
	m->p.status = -ENOMEM;
}

static void mem_free(struct vc_inst *in, struct mem_op *m)
{
	struct mem *n;

	m->p.status = 0;
	if (m->type == 8)
		return;
	list_for_each_entry(n, &in->mem, list)
		if (n->iova == m->iova) {
			list_del(&n->list);
			vcp_map_put(n->map);
			kfree(n);
			return;
		}
	pr_warn("mt6993-vcodec: gives back unknown memory %llx\n", m->iova);
}

/* what VCP asks for; false = not known how to answer */
static bool asked(struct vc_inst *in, void *msg, u32 *len)
{
	struct mem_op *m = msg;

	switch (m->p.msg) {
	case ENC_ASK + 3:
	case DEC_ASK + 5:
		mem_alloc(in, m);
		*len = in->enc ? sizeof(*m) : 64;
		return true;
	case ENC_ASK + 4:
	case DEC_ASK + 6:
		mem_free(in, m);
		*len = in->enc ? sizeof(*m) : 64;
		return true;
	case ENC_ASK + 6:			/* it goes through its list of codecs: 0 only for the wanted one */
	case DEC_ASK + 8:
		m->p.status = m->type == in->codec ? 0 : -1;
		*len = in->enc ? 32 : 40;
		return true;
	case ENC_ASK + 2:			/* finished buffers */
	case DEC_ASK:
		in->event(in->priv);
		*len = in->enc ? 32 : 40;
		return true;
	case DEC_ASK + 9:			/* cache partition; the original does nothing without one */
		m->p.status = 0;
		*len = 40;
		return true;
	}
	/* power, clocks, interrupts: VCP does these itself on this phone. Better no answer than a wrong one. */
	pr_err("mt6993-vcodec: request %x not known: %*ph\n", m->p.msg, 40, msg);
	in->dead = true;
	return false;
}

static void rx(void *priv, u32 from, void *msg, u32 len)
{
	struct vc_prefix *p = msg;
	struct vc_inst *in;
	u32 kind = p->msg & 0xf000;

	dbg(3, "in %x ctx %u name %llx status %d\n", p->msg, p->ctx, p->name, p->status);
	mutex_lock(&insts_lock);
	in = p->name >= NAME0 && p->name < NAME0 + 0x10000 ? idr_find(&insts, p->name - NAME0) : NULL;
	if (!in && p->name == ~0ULL)
		in = opener;
	if (!in) {
		if (kind != ENC_ASYNC && kind != DEC_ASYNC)
			pr_warn("mt6993-vcodec: message %x for unknown %llx\n", p->msg, p->name);
	} else if (kind == ENC_ASYNC || kind == DEC_ASYNC) {
		in->event(in->priv);
	} else if (kind == (in->enc ? ENC_ASK : DEC_ASK)) {
		if (asked(in, msg, &len)) {
			p->msg += 0x1000;
			vcp_send(from == VCP_VENC || from == VCP_VDEC || from == VCP_VDEC_BUFS ? from : VCP_VDEC, msg, len);
		} else {
			complete(&in->done);
		}
	} else if (p->msg == READ_ONCE(in->want)) {
		memcpy(in->reply, msg, sizeof(in->reply));
		in->want = 0;
		complete(&in->done);
	} else {
		pr_warn("mt6993-vcodec: unexpected message %x (status %d)\n", p->msg, p->status);
	}
	mutex_unlock(&insts_lock);
}

static int raw_cmd(struct vc_inst *in, u32 to, void *msg, int len, int ms)
{
	u32 cmd = *(u32 *)msg;
	int ret;
	s32 status;

	if (in->dead || vcp_dead)
		return -EIO;
	reinit_completion(&in->done);
	WRITE_ONCE(in->want, cmd + 0x1000);
	vcp_busy(true);
	ret = vcp_send(to, msg, len);
	if (!ret && !wait_for_completion_timeout(&in->done, msecs_to_jiffies(ms)))
		ret = -ETIMEDOUT;
	vcp_busy(false);
	if (ret || in->dead) {
		pr_err("mt6993-vcodec: no answer to %x (%d); restart the phone to use video again\n", cmd, ret);
		in->dead = vcp_dead = true;
		vcp_dump("no answer");
		return -EIO;
	}
	status = in->reply[4];
	dbg(2, "%llx: command %x: %d\n", in->name, cmd, status);
	return status ? -EINVAL : 0;
}

static int first_cmd(struct vc_inst *in, u32 to, void *msg, int len, int ms)
{
	int ret;

	mutex_lock(&open_lock);
	mutex_lock(&insts_lock);
	opener = in;
	mutex_unlock(&insts_lock);
	ret = raw_cmd(in, to, msg, len, ms);
	mutex_lock(&insts_lock);
	opener = NULL;
	mutex_unlock(&insts_lock);
	mutex_unlock(&open_lock);
	return ret;
}

int vc_cmd(struct vc_inst *in, u32 to, u32 cmd, const void *body, int len)
{
	struct { u32 msg, ctx; u64 vcu; u8 body[48]; } m = { cmd, in->name - NAME0 + 1, in->vcu };
	int ret;

	memcpy(m.body, body, min(len - 16, 48));
	mutex_lock(&in->lock);
	ret = raw_cmd(in, to, &m, len, 3000);
	mutex_unlock(&in->lock);
	return ret;
}

int vc_param(struct vc_inst *in, u32 id, int n, u32 a, u32 b)
{
	u32 body[12] = { id, n, a, b };		/* the decoder leaves the second one 0 */

	return vc_cmd(in, in->enc ? VCP_VENC : VCP_VDEC, in->enc ? 0x1001 : 0xa004, body, 64);
}

static struct vc_inst *inst_new(bool enc, u32 codec, void (*event)(void *), void *priv)
{
	struct vc_inst *in = kzalloc(sizeof(*in), GFP_KERNEL);
	int id;

	if (!in)
		return ERR_PTR(-ENOMEM);
	in->enc = enc;
	in->codec = codec;
	in->event = event;
	in->priv = priv;
	mutex_init(&in->lock);
	init_completion(&in->done);
	INIT_LIST_HEAD(&in->mem);
	mutex_lock(&insts_lock);
	id = idr_alloc_cyclic(&insts, in, 0, 0x10000, GFP_KERNEL);
	mutex_unlock(&insts_lock);
	if (id < 0) {
		kfree(in);
		return ERR_PTR(id);
	}
	in->name = NAME0 + id;
	return in;
}

static void inst_free(struct vc_inst *in)
{
	struct mem *n, *t;

	mutex_lock(&insts_lock);
	idr_remove(&insts, in->name - NAME0);
	mutex_unlock(&insts_lock);
	list_for_each_entry_safe(n, t, &in->mem, list) {
		/* after a crash the codec may still write there: then rather lost */
		if (!in->dead && !vcp_dead)
			vcp_map_put(n->map);
		kfree(n);
	}
	kfree(in);
}

struct vc_inst *vc_open(bool enc, u32 codec, void (*event)(void *), void *priv)
{
	struct { u32 msg, ctx; u64 name; u64 zero; } m = { enc ? 0x1000 : 0xa000 };
	struct vc_inst *in = inst_new(enc, codec, event, priv);
	u32 at, area = enc ? SHM_VENC : SHM_VDEC, len = enc ? SHM_VENC_LEN : SHM_VDEC_LEN, need = enc ? 2976 : 4892;
	int ret;

	if (IS_ERR(in))
		return in;
	m.ctx = in->name - NAME0 + 1;
	m.name = in->name;
	ret = first_cmd(in, enc ? VCP_VENC : VCP_VDEC, &m, sizeof(m), 5000);
	if (ret)
		goto fail;
	in->vcu = in->reply[6] | (u64)in->reply[7] << 32;
	at = (in->vcu & 0x0fffffff) - (vcp_shm_iova() & 0x0fffffff);
	if (at < area || at + need > area + len) {
		pr_err("mt6993-vcodec: settings at %llx?\n", in->vcu);
		in->dead = true;
		ret = -EIO;
		goto fail;
	}
	in->vsi = vcp_shm(at);
	dbg(1, "%llx: %s open, codec %u, settings +%x\n", in->name, enc ? "encoder" : "decoder", codec, at);
	return in;
fail:
	inst_free(in);
	return ERR_PTR(ret);
}

void vc_close(struct vc_inst *in)
{
	u8 zero[8] = {};

	if (IS_ERR_OR_NULL(in))
		return;
	vc_cmd(in, in->enc ? VCP_VENC : VCP_VDEC, in->enc ? 0x1003 : 0xa002, zero, 24);
	dbg(1, "%llx: closed\n", in->name);
	inst_free(in);
}

/* a table of the decoder's abilities */
int vc_query(u32 id, void *to, int len)
{
	struct { u32 msg, ctx; u64 name, zero, data; u32 id, pad; } m = { 0xa100 };
	struct vc_inst *in = inst_new(false, 0, NULL, NULL);
	u32 at;
	int ret;

	if (IS_ERR(in))
		return PTR_ERR(in);
	m.name = m.data = in->name;
	m.id = id;
	ret = first_cmd(in, VCP_VDEC, &m, sizeof(m), 3000);
	if (!ret) {
		at = (in->reply[8] & 0x0fffffff) - (vcp_shm_iova() & 0x0fffffff);
		if (at >= SHM_VDEC && at + len <= SHM_VDEC + SHM_VDEC_LEN)
			memcpy(to, vcp_shm(at), len);
		else
			ret = -ERANGE;
	}
	inst_free(in);
	return ret;
}

/* ---- buffers ---- */

static u32 pages_sum(struct sg_table *sgt)
{
	struct scatterlist *sg;
	u32 sum = 0;
	int i;

	for_each_sgtable_dma_sg(sgt, sg, i) {
		u64 v[2] = { sg_dma_address(sg), sg_dma_len(sg) };

		sum = crc32_le(sum, (u8 *)v, sizeof(v));
	}
	return sum;
}

/* makes sure that VCP sees the buffer's pages */
int vc_buf_map(struct vb2_buffer *vb)
{
	struct vc_buf *b = to_vc(vb);
	struct sg_table *sgt = vb2_dma_sg_plane_desc(vb, 0);
	struct vcp_map *m;
	u32 sum;

	if (!sgt)
		return -EINVAL;
	sum = pages_sum(sgt);
	if (b->map && b->sum == sum)
		return 0;
	vc_buf_cleanup(vb);
	m = vcp_map_sgt(sgt, &b->iova);
	if (IS_ERR(m))
		return PTR_ERR(m);
	b->map = m;
	b->sum = sum;
	return 0;
}

int vc_buf_init(struct vb2_buffer *vb)
{
	return vc_buf_map(vb);
}

void vc_buf_cleanup(struct vb2_buffer *vb)
{
	struct vc_buf *b = to_vc(vb);

	vcp_map_put(b->map);		/* the decoder holds its own reference while it needs the picture */
	b->map = NULL;
}

int vc_queue_init(struct vb2_queue *q, void *priv, const struct vb2_ops *ops, u32 type, struct mutex *lock)
{
	q->type = type;
	q->io_modes = VB2_MMAP | VB2_DMABUF;
	q->drv_priv = priv;
	q->ops = ops;
	q->mem_ops = &vb2_dma_sg_memops;
	q->buf_struct_size = sizeof(struct vc_buf);
	q->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
	q->dev = &vc.pdev->dev;
	q->lock = lock;
	q->bidirectional = type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;	/* pictures are read as references too */
	return vb2_queue_init(q);
}

int vc_querycap(struct file *file, void *priv, struct v4l2_capability *cap)
{
	struct video_device *vfd = video_devdata(file);

	strscpy(cap->driver, "mt6993-vcodec", sizeof(cap->driver));
	strscpy(cap->card, vfd->name, sizeof(cap->card));
	return 0;
}

/* the phone falls asleep: no new work, and what the hardware has gets finished; the programs just wait longer */
static int sleeping(struct notifier_block *nb, unsigned long what, void *p)
{
	int i;

	for (i = 0; i < 2; i++) {
		if (!vc.m2m[i])
			continue;
		if (what == PM_SUSPEND_PREPARE || what == PM_HIBERNATION_PREPARE)
			v4l2_m2m_suspend(vc.m2m[i]);
		else if (what == PM_POST_SUSPEND || what == PM_POST_HIBERNATION)
			v4l2_m2m_resume(vc.m2m[i]);
	}
	if (what == PM_SUSPEND_PREPARE || what == PM_HIBERNATION_PREPARE) {
		msleep(50);		/* the decoder answers before a picture is finished; the largest take some 10 ms */
		flush_workqueue(vc.copy_wq);
		dbg(1, "paused for the sleep\n");
	}
	return NOTIFY_OK;
}

static struct notifier_block sleep_nb = { .notifier_call = sleeping };

static int __init vcodec_init(void)
{
	int ret, i;

	vc.pdev = platform_device_register_simple("mt6993-vcodec", -1, NULL, 0);
	if (IS_ERR(vc.pdev))
		return PTR_ERR(vc.pdev);
	mutex_init(&vc.lock);
	strscpy(vc.v4l2.name, "mt6993-vcodec", sizeof(vc.v4l2.name));
	ret = dma_coerce_mask_and_coherent(&vc.pdev->dev, DMA_BIT_MASK(36));
	dma_set_max_seg_size(&vc.pdev->dev, UINT_MAX);
	ret = ret ?: v4l2_device_register(&vc.pdev->dev, &vc.v4l2);
	if (ret)
		goto dev;
	ret = vcp_register(rx, NULL);
	if (ret) {
		dev_err(&vc.pdev->dev, "the helper processor is not running (%d)\n", ret);
		goto v4l2;
	}
	for (i = 0; i < 2; i++) {
		vc.wq[i] = alloc_ordered_workqueue("vcodec-%s", WQ_HIGHPRI, i ? "dec" : "enc");
		if (!vc.wq[i])
			ret = -ENOMEM;
	}
	vc.copy_wq = alloc_workqueue("vcodec-copy", WQ_HIGHPRI | WQ_UNBOUND, 0);
	if (!vc.copy_wq)
		ret = -ENOMEM;
	ret = ret ?: vc_enc_register();
	if (!ret && vc_dec_register())
		dev_warn(&vc.pdev->dev, "no decoder\n");
	if (!ret) {
		register_pm_notifier(&sleep_nb);
		return 0;
	}
	for (i = 0; i < 2; i++)
		if (vc.wq[i])
			destroy_workqueue(vc.wq[i]);
	if (vc.copy_wq)
		destroy_workqueue(vc.copy_wq);
	vcp_unregister();
v4l2:
	v4l2_device_unregister(&vc.v4l2);
dev:
	platform_device_unregister(vc.pdev);
	return ret;
}

static void __exit vcodec_exit(void)
{
	int i;

	unregister_pm_notifier(&sleep_nb);
	for (i = 0; i < 2; i++) {
		if (vc.vfd[i])
			video_unregister_device(vc.vfd[i]);
		if (vc.m2m[i])
			v4l2_m2m_release(vc.m2m[i]);
	}
	vcp_unregister();
	for (i = 0; i < 2; i++)
		destroy_workqueue(vc.wq[i]);
	destroy_workqueue(vc.copy_wq);
	v4l2_device_unregister(&vc.v4l2);
	platform_device_unregister(vc.pdev);
	idr_destroy(&insts);
}

module_init(vcodec_init);
module_exit(vcodec_exit);
MODULE_DESCRIPTION("MT6993 hardware video encoder and decoder");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
