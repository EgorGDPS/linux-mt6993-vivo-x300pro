// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 video decoder (V4L2 stateful). VCP parses the stream, says how large the pictures are and how many it needs, and keeps
 * using shown pictures as references: such a buffer may be queued again by the user, but goes to VCP only when it is free there.
 * Offsets are those of struct vdec_vsi in the phone's firmware.
 *
 * Two ways to hand over pictures, the firmware chooses (vsi byte 4096): 0 = one with each piece of stream; 2 = beforehand, in
 * messages of their own. 1 (it asks for one) is not written.
 */
#include <linux/dma-buf.h>
#include "vcodec.h"

#define START		0xa001
#define RESET		0xa003
#define PICTURE		0xa005
enum { FLUSH, DRAIN, DRAIN_END };		/* RESET */
enum { D_COMPRESSION = 2, D_PARAMS = 20, D_DVFS = 21 };

static int compression = 2;
module_param(compression, int, 0644);
MODULE_PARM_DESC(compression, "of the hardware's own pictures: 2 off (only these can be read), 0 and 1 on");

#define PLACES		64
#define BS_LIST		0		/* used up pieces of stream: u64 [64], read, write, count */
#define FREE_LIST	528		/* pictures not needed any more: 24 bytes [64], read, write, count */
#define DISP_LIST	2080		/* pictures to be shown, in order */

#define CHG_SIZE	0x01		/* changed_info */
#define CHG_BAD		0x04
#define CHG_MORE	0x10

static bool share;
module_param(share, bool, 0644);
MODULE_PARM_DESC(share, "let pictures be shared with the GPU without a copy (default no: Mesa shows them green)");

#define PICS		64
#define PIC0		0x100		/* our names for pictures and pieces of stream */
#define BS0		0x1000

static const struct coded { u32 fourcc; u8 codec; } codeds[] = {
	{ V4L2_PIX_FMT_H264, 1 }, { V4L2_PIX_FMT_HEVC, 2 }, { V4L2_PIX_FMT_VP9, 5 }, { V4L2_PIX_FMT_AV1, 12 }, { V4L2_PIX_FMT_VP8, 4 },
};
static u32 known[128 * 4];		/* the firmware's table: fourcc, type, planes, 0 */
static bool asked_caps;

/*
 * The hardware makes tiled pictures and reads them again as references. It gets pictures of ours; finished ones are copied
 * line by line into the buffers of the user, who can do with them whatever they like.
 */
struct pic {
	struct vcp_map *map;
	const u8 *va;
	u64 iova;
	u32 fourcc, w, h, size[2];
	struct v4l2_rect crop;
	bool vcp;				/* VCP may write or read it */
	bool ready;				/* to be copied, or being copied */
	struct list_head list;
	u64 ts;
	u16 type;
};

enum state { HEADER, WAIT_USER, RUN };	/* looking for the first header; for the user's reply to a new size; decoding */

struct dec_ctx {
	struct v4l2_fh fh;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *c_min;
	struct mutex lock;
	struct work_struct work;
	const struct coded *coded;
	u32 in_size, w, h;			/* OUTPUT queue */
	u32 seq[2];

	struct vc_inst *in;
	enum state state;
	bool failed, stopped;			/* stopped: LAST was or will be sent */
	bool drain_now, want_last;		/* want_last: an empty last buffer, as soon as there is one */
	struct vb2_v4l2_buffer *drain_after;
	u8 mode, async;

	struct { u32 fourcc, crop_w, crop_h, crop_x, crop_y, w, h, size[2], depth, dpb; } fmt;
	u32 colorspace, xfer, ycbcr, quant;
	struct mutex list_lock;			/* lists, pics, ready */
	struct pic pics[PICS];
	struct list_head ready;			/* pictures in the order of showing */
	struct work_struct copy;
	bool copying, cap_on;
	const struct v4l2_event *with_last;	/* goes out behind the last buffer */
	bool last_wanted;			/* the newest one in `ready` is the last before a stop */
	int extra;
	bool end_seen;
	int tries;
	bool eight;				/* 8 bits also for a stream with 10 */
	struct { u32 fourcc, w, h, size; } bufs;	/* what the buffers for pictures were made for */
	wait_queue_head_t wq;
};

static struct dec_ctx *to_ctx(struct file *file) { return container_of(file_to_v4l2_fh(file), struct dec_ctx, fh); }

static const struct v4l2_event eos = { .type = V4L2_EVENT_EOS };
static const struct v4l2_event new_size = {
	.type = V4L2_EVENT_SOURCE_CHANGE, .u.src_change.changes = V4L2_EVENT_SRC_CH_RESOLUTION,
};

/* ---- buffers that go to VCP and come back ---- */

static bool deep(u32 fourcc) { return fourcc == V4L2_PIX_FMT_MT2110T || fourcc == V4L2_PIX_FMT_P010; }

/* eight: the user wants 8 bits, whatever the stream has (ffmpeg knows no P010 here) */
static u32 out_fourcc(u32 fourcc, bool eight) { return deep(fourcc) && !eight ? V4L2_PIX_FMT_P010 : V4L2_PIX_FMT_NV12; }

/* what the user gets: the visible part, lines of 64 pixels, the colours right behind */
static u32 out_line(u32 out, u32 w) { return ALIGN(w, 64) * (out == V4L2_PIX_FMT_P010 ? 2 : 1); }
static u32 out_total(u32 out, u32 w, u32 h) { return out_line(out, w) * (h + (h + 1) / 2); }
static u32 out_now(struct dec_ctx *c) { return out_fourcc(c->fmt.fourcc, c->eight); }
static u32 total(struct dec_ctx *c) { return out_total(out_now(c), c->fmt.crop_w, c->fmt.crop_h); }

static void show(struct dec_ctx *c, struct vb2_v4l2_buffer *b, bool last, bool bad)
{
	b->field = V4L2_FIELD_NONE;
	b->sequence = c->seq[1]++;
	if (last)
		b->flags |= V4L2_BUF_FLAG_LAST;
	v4l2_m2m_buf_done(b, bad ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	if (last && c->with_last)		/* not earlier: ffmpeg and GStreamer stop reading at once */
		v4l2_event_queue_fh(&c->fh, c->with_last);
	if (last)
		c->with_last = NULL;
}

/* the empty last buffer, now or as soon as there is one */
static void show_empty_last(struct dec_ctx *c)
{
	struct vb2_v4l2_buffer *b = v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx);

	if (!b) {
		c->want_last = true;
		if (c->with_last == &new_size) {	/* the user may wait for it before giving a buffer */
			v4l2_event_queue_fh(&c->fh, &new_size);
			c->with_last = NULL;
		}
		return;
	}
	c->want_last = false;
	vb2_set_plane_payload(&b->vb2_buf, 0, 0);
	show(c, b, true, false);
}

/* ---- from tiles to lines ---- */

typedef unsigned __int128 u128_16;

/* `h` lines from line `y0` on out of tiles of 16 bytes x `th` lines; w = of the whole picture, x0 a multiple of 16 */
static void copy_tiles(u8 *to, u32 line, const u8 *from, u32 w, u32 x0, u32 cw, u32 y0, u32 h, u32 th)
{
	u32 y, x, l, a, n;

	for (y = y0; y < y0 + h; y += n) {
		const u8 *row = from + y / th * th * w + x0 * th;

		a = y % th;
		n = min(th - a, y0 + h - y);
		for (x = 0; x < cw; x += 16, row += 16 * th) {
			const u128_16 *t = (const u128_16 *)row + a;
			u8 *d = to + x;

			for (l = 0; l < n; l++, d += line)
				*(u128_16 *)d = t[l];
		}
		to += n * line;
	}
}

/* 10 bits: every 4 lines of a tile are 16 bytes with the low bits (2 for each line) and 64 with the high ones */
static void copy_tiles_10(u8 *to, u32 line, const u8 *from, u32 w, u32 x0, u32 cw, u32 y0, u32 h, u32 th, bool eight)
{
	u32 y, x, i, k;

	for (y = y0; y < y0 + h; y++, to += line) {
		const u8 *row = from + (y / th * th * w + x0 * th) / 4 * 5 + y % th / 4 * 80;

		k = y % 4;
		for (x = 0; x < cw; x += 16, row += th * 20)
			if (eight)
				memcpy(to + x, row + 16 + k * 16, 16);
			else for (i = 0; i < 16; i++)
				((u16 *)to)[x + i] = row[16 + k * 16 + i] << 8 | (row[i] >> (k * 2) & 3) << 6;
	}
}

static void copy_lines(u8 *to, u32 line, const u8 *from, u32 from_line, u32 n, u32 h)
{
	for (; h--; to += line, from += from_line)
		memcpy(to, from, n);
}

/* 16 bits a value to its upper 8 */
static void copy_upper(u8 *to, u32 line, const u8 *from, u32 from_line, u32 n, u32 h)
{
	u32 x;

	for (; h--; to += line, from += from_line)
		for (x = 0; x < n; x++)
			to[x] = from[2 * x + 1];
}

static void copy_picture(u8 *to, const struct pic *p, bool eight)
{
	const u8 *c = p->va + p->size[0];
	u32 line = out_line(out_fourcc(p->fourcc, eight), p->crop.width), x = p->crop.left & ~15, y = p->crop.top, cw = p->crop.width, h = p->crop.height;
	u8 *to_c = to + line * h;

	switch (p->fourcc) {
	case V4L2_PIX_FMT_MM21:
		copy_tiles(to, line, p->va, p->w, x, cw, y, h, 32);
		copy_tiles(to_c, line, c, p->w, x, cw, y / 2, (h + 1) / 2, 16);
		break;
	case V4L2_PIX_FMT_MT2110T:
		copy_tiles_10(to, line, p->va, p->w, x, cw, y, h, 32, eight);
		copy_tiles_10(to_c, line, c, p->w, x, cw, y / 2, (h + 1) / 2, 16, eight);
		break;
	case V4L2_PIX_FMT_P010:
		if (eight) {
			copy_upper(to, line, p->va + (y * p->w + x) * 2, p->w * 2, cw, h);
			copy_upper(to_c, line, c + (y / 2 * p->w + x) * 2, p->w * 2, ALIGN(cw, 2), (h + 1) / 2);
			break;
		}
		copy_lines(to, line, p->va + (y * p->w + x) * 2, p->w * 2, cw * 2, h);
		copy_lines(to_c, line, c + (y / 2 * p->w + x) * 2, p->w * 2, ALIGN(cw, 2) * 2, (h + 1) / 2);
		break;
	default:
		copy_lines(to, line, p->va + y * p->w + x, p->w, cw, h);
		copy_lines(to_c, line, c + y / 2 * p->w + x, p->w, ALIGN(cw, 2), (h + 1) / 2);
	}
}

static bool known_layout(u32 fourcc, u32 w, u32 h, const u32 *size)
{
	u32 y = w * h;

	if (w & 15 || h & 31 || w > 8192 || h > 8192)
		return false;
	if (fourcc == V4L2_PIX_FMT_MT2110T)
		y = y / 4 * 5;
	else if (fourcc == V4L2_PIX_FMT_P010)
		y *= 2;
	else if (fourcc != V4L2_PIX_FMT_MM21 && fourcc != V4L2_PIX_FMT_NV12)
		return false;
	return size[0] >= y && size[1] >= y / 2 && size[0] < SZ_256M && size[1] < SZ_256M;
}

static void copy_work(struct work_struct *work)
{
	struct dec_ctx *c = container_of(work, struct dec_ctx, copy);
	struct vb2_v4l2_buffer *b;
	struct pic *p;
	ktime_t t;
	bool last, bad;
	u32 n;
	u8 *to;

	mutex_lock(&c->list_lock);
	while (c->cap_on && !list_empty(&c->ready)) {
		b = v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx);
		if (!b)
			break;
		p = list_first_entry(&c->ready, struct pic, list);
		list_del_init(&p->list);
		c->copying = true;
		mutex_unlock(&c->list_lock);

		t = ktime_get();
		n = out_total(out_fourcc(p->fourcc, c->eight), p->crop.width, p->crop.height);
		to = vb2_plane_vaddr(&b->vb2_buf, 0);
		bad = !to || vb2_plane_size(&b->vb2_buf, 0) < n;
		if (!bad) {
			vcp_sync_cpu(p->map);
			copy_picture(to, p, c->eight);
			/* out of the caches: they get dropped later */
			dma_sync_sgtable_for_device(&vc.pdev->dev, vb2_dma_sg_plane_desc(&b->vb2_buf, 0), DMA_BIDIRECTIONAL);
		}
		vb2_set_plane_payload(&b->vb2_buf, 0, bad ? 0 : n);
		dbg(3, "copied %ld in %lld us\n", (long)(p - c->pics), ktime_us_delta(ktime_get(), t));

		mutex_lock(&c->list_lock);
		b->vb2_buf.timestamp = p->ts;
		b->flags &= ~(V4L2_BUF_FLAG_KEYFRAME | V4L2_BUF_FLAG_PFRAME | V4L2_BUF_FLAG_BFRAME | V4L2_BUF_FLAG_LAST);
		b->flags |= p->type == 0 ? V4L2_BUF_FLAG_KEYFRAME : p->type == 1 ? V4L2_BUF_FLAG_PFRAME : V4L2_BUF_FLAG_BFRAME;
		p->ready = false;
		c->copying = false;
		last = c->last_wanted && list_empty(&c->ready);
		if (last)
			c->last_wanted = false;
		show(c, b, last, bad);
	}
	mutex_unlock(&c->list_lock);
	v4l2_m2m_try_schedule(c->fh.m2m_ctx);		/* there is a free picture again */
}

/* ---- our pictures ---- */

static int limit(struct dec_ctx *c) { return min(c->fmt.dpb + 5 + c->extra, (u32)PICS); }

static bool can_get(struct dec_ctx *c)
{
	int i, n = 0;

	for (i = 0; i < PICS; i++)
		n += c->pics[i].vcp || c->pics[i].ready;
	return n < limit(c);
}

static void pic_drop(struct pic *p)
{
	vcp_map_put(p->map);
	memset(p, 0, sizeof(*p));
	INIT_LIST_HEAD(&p->list);
}

/* a free picture of the present size, or -1 */
static int pic_get(struct dec_ctx *c)
{
	struct pic *p;
	int i, empty = -1;

	if (!can_get(c))
		return -1;
	for (i = 0; i < PICS; i++) {
		p = &c->pics[i];
		if (p->vcp || p->ready)
			continue;
		if (p->map && p->fourcc == c->fmt.fourcc && p->w == c->fmt.w && p->h == c->fmt.h &&
		    p->size[0] == c->fmt.size[0] && p->size[1] == c->fmt.size[1])
			return i;
		if (empty < 0 || (c->pics[empty].map && !p->map))
			empty = i;
	}
	if (empty < 0)
		return -1;
	p = &c->pics[empty];
	pic_drop(p);
	p->map = vcp_alloc(c->fmt.size[0] + c->fmt.size[1], &p->iova);
	if (!IS_ERR(p->map))
		p->va = vcp_vmap(p->map);
	if (!p->va) {
		if (IS_ERR(p->map))
			p->map = NULL;
		pic_drop(p);
		return -1;
	}
	p->fourcc = c->fmt.fourcc;
	p->w = c->fmt.w;
	p->h = c->fmt.h;
	p->size[0] = c->fmt.size[0];
	p->size[1] = c->fmt.size[1];
	return empty;
}

/* VCP needs no picture any more */
static void take_back(struct dec_ctx *c)
{
	int i, n = 0;

	for (i = 0; i < PICS; i++) {
		n += c->pics[i].vcp;
		c->pics[i].vcp = false;
	}
	if (n)
		dbg(1, "%d pictures not given back by themselves\n", n);
}

static void forget_ready(struct dec_ctx *c)
{
	struct pic *p, *t;

	list_for_each_entry_safe(p, t, &c->ready, list) {
		list_del_init(&p->list);
		p->ready = false;
	}
}

static void bs_done(struct dec_ctx *c, u64 name)
{
	struct vb2_queue *q = v4l2_m2m_get_src_vq(c->fh.m2m_ctx);
	struct vb2_buffer *vb = name >= BS0 ? vb2_get_buffer(q, name - BS0) : NULL;
	struct vc_buf *b;

	if (!vb)
		return;
	b = to_vc(vb);
	if (!b->in_vcp) {			/* the worker has not come so far yet, or it is not used up and stays */
		b->early = true;
		return;
	}
	b->in_vcp = false;
	b->m2m.vb.sequence = c->seq[0]++;
	v4l2_m2m_buf_done(&b->m2m.vb, VB2_BUF_STATE_DONE);
}

/*
 * One entry of a list; false = empty. VCP adds to the count while we take away from it, so that one can be wrong. Each place
 * has one writer only: they decide, and the count is made new from them (VCP looks at it to see if the list is full).
 */
static bool take(struct vc_inst *in, int list, int size, void *e)
{
	int ctl = list + size * PLACES;
	u32 i = get32(in, ctl), w = get32(in, ctl + 4);

	if (i == w || i >= PLACES || w >= PLACES)
		return false;
	rmb();
	memcpy(e, in->vsi + list + i * size, size);
	i = (i + 1) % PLACES;
	set32(in, ctl, i);
	set32(in, ctl + 8, (get32(in, ctl + 4) - i) % PLACES);
	wmb();
	return true;
}

static void collect(struct dec_ctx *c)
{
	struct { u64 name, ts; u16 field, type; u8 flags, pad[3]; } e;
	struct pic *p;
	u64 bs;
	int n;

	if (!c->in || !c->in->vsi)
		return;
	for (n = 0; n < PLACES && take(c->in, DISP_LIST, 24, &e); n++) {
		dbg(3, "show %llx ts %llu type %u flags %x\n", e.name, e.ts, e.type, e.flags);
		if (e.name < PIC0 || e.name >= PIC0 + PICS)
			continue;
		p = &c->pics[e.name - PIC0];
		if (!p->vcp || p->ready || e.flags & 2)		/* 2: nothing in it, it only comes back */
			continue;
		p->ts = e.ts;
		p->crop = (struct v4l2_rect){ c->fmt.crop_x, c->fmt.crop_y, c->fmt.crop_w, c->fmt.crop_h };
		p->type = e.type;
		p->ready = true;
		list_add_tail(&p->list, &c->ready);
	}
	for (n = 0; n < PLACES && take(c->in, FREE_LIST, 24, &e); n++) {
		dbg(3, "free %llx flags %x\n", e.name, e.flags);
		if (e.flags & 1)
			c->end_seen = true;
		if (e.name >= PIC0 && e.name < PIC0 + PICS)
			c->pics[e.name - PIC0].vcp = false;
	}
	if (!list_empty(&c->ready))
		queue_work(vc.copy_wq, &c->copy);
	for (n = 0; n < PLACES && take(c->in, BS_LIST, 8, &bs); n++)
		bs_done(c, bs);
}

/* from the message thread; answers wait until this is done */
static void event(void *priv)
{
	struct dec_ctx *c = priv;

	mutex_lock(&c->list_lock);
	if (c->async)			/* otherwise the worker takes them when the command is answered */
		collect(c);
	mutex_unlock(&c->list_lock);
	wake_up(&c->wq);
	if (c->async)
		v4l2_m2m_try_schedule(c->fh.m2m_ctx);
}

static void modes(struct dec_ctx *c)
{
	u8 mode = c->in->vsi[4096], async = c->in->vsi[4097];

	if (mode != c->mode || async != c->async)
		dbg(1, "pictures handed over: %u, asynchronous: %u, low power: %u\n", mode, async, c->in->vsi[4099]);
	c->mode = mode;
	c->async = async;
}

static int reset(struct dec_ctx *c, u32 how)
{
	u32 body[2] = { how };
	int ret = vc_cmd(c->in, VCP_VDEC, RESET, body, 24);

	mutex_lock(&c->list_lock);
	collect(c);
	mutex_unlock(&c->list_lock);
	modes(c);
	return ret;
}

/* mode 2: a picture beforehand; -1: no more */
static int give_picture(struct dec_ctx *c, int nr)
{
	struct { u32 id, zero; u64 name, y, c, general; s32 size; u32 nr; } m = { 10, 0, 0, 0, 0, -1ULL, 0, 0 };

	if (nr >= 0) {
		m.name = PIC0 + nr;
		m.y = c->pics[nr].iova;
		m.c = m.y + c->fmt.size[0];
		m.nr = nr;
	}
	return vc_cmd(c->in, VCP_VDEC_BUFS, PICTURE, &m, 64);
}

/* the number of a picture that is VCP's from now on, or -1 */
static int pic_for_vcp(struct dec_ctx *c)
{
	int nr;

	mutex_lock(&c->list_lock);
	nr = pic_get(c);
	if (nr >= 0)
		c->pics[nr].vcp = true;
	mutex_unlock(&c->list_lock);
	return nr;
}

/* ---- decoding ---- */

static void read_format(struct dec_ctx *c)
{
	struct vc_inst *in = c->in;
	u32 *d = (u32 *)(in->vsi + 3984);

	c->fmt.w = get32(in, 3928);
	c->fmt.h = get32(in, 3932);
	c->fmt.size[0] = get32(in, 3936);
	c->fmt.size[1] = get32(in, 3940);
	c->fmt.depth = get32(in, 3968);
	c->fmt.fourcc = get32(in, 3976);
	c->fmt.crop_x = get32(in, 4056);
	c->fmt.crop_y = get32(in, 4060);
	c->fmt.crop_w = get32(in, 4064) ?: get32(in, 3920);
	c->fmt.crop_h = get32(in, 4068) ?: get32(in, 3924);
	if (c->fmt.crop_w > c->fmt.w || c->fmt.crop_x > c->fmt.w - c->fmt.crop_w ||
	    c->fmt.crop_h > c->fmt.h || c->fmt.crop_y > c->fmt.h - c->fmt.crop_h) {
		c->fmt.crop_x = c->fmt.crop_y = 0;
		c->fmt.crop_w = c->fmt.w;
		c->fmt.crop_h = c->fmt.h;
	}
	c->fmt.dpb = clamp(get32(in, 3704), 1u, 32u);
	c->extra = 0;
	mutex_lock(&c->list_lock);
	for (int i = 0; i < PICS; i++)		/* of the old size; the others follow when they are needed again */
		if (!c->pics[i].vcp && !c->pics[i].ready)
			pic_drop(&c->pics[i]);
	mutex_unlock(&c->list_lock);
	dbg(1, "%ux%u in %ux%u, sizes %u %u, depth %u layout %u format %.4s, crop %u,%u, %u pictures, colour %u %u %u %u %u %u\n",
	    c->fmt.crop_w, c->fmt.crop_h, c->fmt.w, c->fmt.h, c->fmt.size[0], c->fmt.size[1], c->fmt.depth, get32(in, 3972),
	    (char *)&c->fmt.fourcc, c->fmt.crop_x, c->fmt.crop_y, c->fmt.dpb, d[0], d[1], d[2], d[3], d[4], d[5]);
}

static int decoder_open(struct dec_ctx *c)
{
	struct vc_inst *in = vc_open(false, c->coded->codec, event, c);

	if (IS_ERR(in))
		return PTR_ERR(in);
	set32(in, 3640, c->w);
	set32(in, 3644, c->h);
	set32(in, 3880, 2);			/* two planes, in one buffer */
	set32(in, 4624, -1);
	set32(in, 4832, in->name & 0xfff);
	set32(in, 4868, 30);
	set32(in, 4872, 30);
	set32(in, 4880, c->coded->fourcc);
	set32(in, 4888, 1);
	wmb();
	mutex_lock(&c->list_lock);
	c->in = in;
	mutex_unlock(&c->list_lock);
	c->state = HEADER;
	c->mode = c->async = 0;
	modes(c);
	if (compression)
		vc_param(in, D_COMPRESSION, 0, compression, 0);
	if (dvfs && !vc_param(in, D_DVFS, 0, 0, 0))
		dbg(1, "clock wanted: %u\n", get32(in, 4884));
	return in->dead ? -EIO : 0;
}

static void decoder_close(struct dec_ctx *c)
{
	struct vc_inst *in;

	if (c->in && dvfs)
		vc_param(c->in, D_DVFS, 0, 4, 0);
	mutex_lock(&c->list_lock);
	in = c->in;
	c->in = NULL;
	mutex_unlock(&c->list_lock);
	vc_close(in);
	mutex_lock(&c->list_lock);
	take_back(c);
	mutex_unlock(&c->list_lock);
}

/* one piece of stream, with a picture or (header only, or mode 2) without; the change bits or an error */
static int decode(struct dec_ctx *c, struct vb2_v4l2_buffer *src, int nr)
{
	struct vc_buf *s = to_vc(&src->vb2_buf);
	struct vc_inst *in = c->in;
	u32 body[6] = { vb2_get_plane_payload(&src->vb2_buf, 0), vb2_plane_size(&src->vb2_buf, 0), src->flags };
	int ret;

	mutex_lock(&c->list_lock);
	s->early = false;
	mutex_unlock(&c->list_lock);
	set64(in, 3864, BS0 + src->vb2_buf.index);
	set64(in, 3712, s->iova);
	set64(in, 3728, 0);
	set64(in, 3872, 0);
	set32(in, 3884, 0xff);
	if (nr >= 0) {
		set64(in, 3736, c->pics[nr].iova);
		set64(in, 3744, c->pics[nr].iova + c->fmt.size[0]);
		set64(in, 3872, PIC0 + nr);
		set32(in, 3884, nr);
		set32(in, 4624, -1);
		set32(in, 4628, 0);
	}
	set64(in, 3912, src->vb2_buf.timestamp);
	in->vsi[4100] = 0;
	wmb();
	ret = vc_cmd(in, VCP_VDEC, START, body, 40);
	if (ret == -EIO)
		return ret;
	modes(c);
	return ret ?: get32(in, 3708);
}

/* everything decoded so far goes out; the last picture is marked */
static int drain(struct dec_ctx *c, const struct v4l2_event *then)
{
	int ret;

	mutex_lock(&c->list_lock);
	c->stopped = true;
	c->with_last = then;
	c->end_seen = false;
	mutex_unlock(&c->list_lock);
	ret = c->state == HEADER ? 0 : reset(c, c->mode ? DRAIN_END : DRAIN);
	if (!ret && c->mode && c->state != HEADER)	/* its pictures come by themselves, then one marked as the end */
		wait_event_timeout(c->wq, READ_ONCE(c->end_seen), msecs_to_jiffies(500));
	mutex_lock(&c->list_lock);
	collect(c);
	if (c->copying || !list_empty(&c->ready))
		c->last_wanted = true;
	else
		show_empty_last(c);
	mutex_unlock(&c->list_lock);
	return ret;
}

static bool fits(struct dec_ctx *c)
{
	return c->bufs.fourcc == out_now(c) && c->bufs.w == c->fmt.crop_w && c->bufs.h == c->fmt.crop_h && c->bufs.size == total(c);
}

static void step(struct dec_ctx *c)
{
	struct v4l2_m2m_ctx *m = c->fh.m2m_ctx;
	struct vb2_v4l2_buffer *src;
	struct vc_buf *s;
	bool first;
	int chg, nr = -1;

	if (c->state == RUN && c->mode == 2)
		while ((nr = pic_for_vcp(c)) >= 0)
			if (give_picture(c, nr))
				goto fail;
	if (c->drain_now) {
		c->drain_now = false;
		if (drain(c, &eos))
			goto fail;
		return;
	}
	src = v4l2_m2m_next_src_buf(m);
	if (!src || c->stopped)
		return;
	s = to_vc(&src->vb2_buf);
	if (!vb2_get_plane_payload(&src->vb2_buf, 0)) {
		chg = 0;
	} else {
		if (c->state == RUN && !c->mode) {
			nr = pic_for_vcp(c);
			if (nr < 0)
				return;
		}
		chg = decode(c, src, nr);
		if (chg)
			dbg(2, "piece %u: %d\n", src->vb2_buf.index, chg);
		if (chg == -EIO)
			goto fail;
	}
	if (chg > 0 && chg & CHG_BAD) {
		v4l2_err(&vc.v4l2, "stream not supported by the hardware\n");
		goto fail;
	}
	if (chg > 0 && chg & (CHG_SIZE | CHG_MORE)) {
		/* the piece is not used up */
		mutex_lock(&c->list_lock);
		collect(c);			/* s->in_vcp is not set: it stays */
		if (chg & CHG_MORE)
			c->extra++;
		mutex_unlock(&c->list_lock);
		if (!(chg & CHG_SIZE)) {
			if (++c->tries > 2 * PICS)
				goto fail;
			return;
		}
		if (c->state == RUN) {		/* what is left in the old size, then the mark */
			if (drain(c, &new_size))
				goto fail;
			c->stopped = false;
		}
		first = c->state == HEADER;
		read_format(c);
		if (!known_layout(c->fmt.fourcc, c->fmt.w, c->fmt.h, c->fmt.size)) {
			v4l2_err(&vc.v4l2, "layout %.4s not known\n", (char *)&c->fmt.fourcc);
			goto fail;
		}
		/* some start with a guess (ffmpeg); when it was right they do not react to the event */
		c->state = first && vb2_is_streaming(v4l2_m2m_get_dst_vq(m)) && fits(c) ? RUN : WAIT_USER;
		if (first)
			v4l2_event_queue_fh(&c->fh, &new_size);
		return;
	}
	c->tries = 0;
	/* used up; its buffer comes back through the list, perhaps later */
	v4l2_m2m_src_buf_remove(m);
	mutex_lock(&c->list_lock);
	s->in_vcp = true;
	collect(c);
	if (chg < 0 || !c->async || s->early || !vb2_get_plane_payload(&src->vb2_buf, 0))
		bs_done(c, BS0 + src->vb2_buf.index);
	mutex_unlock(&c->list_lock);
	if (cmpxchg(&c->drain_after, src, NULL) == src) {
		if (drain(c, &eos))
			goto fail;
	}
	return;
fail:
	c->failed = true;
	c->stopped = true;
	v4l2_err(&vc.v4l2, "decoding failed\n");
	vb2_queue_error(v4l2_m2m_get_src_vq(m));
	vb2_queue_error(v4l2_m2m_get_dst_vq(m));
}

static void dec_work(struct work_struct *work)
{
	struct dec_ctx *c = container_of(work, struct dec_ctx, work);

	if (!c->failed && c->in)
		step(c);
	v4l2_m2m_job_finish(vc.m2m[1], c->fh.m2m_ctx);
}

static void dec_run(void *priv)
{
	struct dec_ctx *c = priv;

	queue_work(vc.wq[1], &c->work);
}

static int dec_ready(void *priv)
{
	struct dec_ctx *c = priv;
	struct v4l2_m2m_ctx *m = c->fh.m2m_ctx;

	if (c->failed || !c->in || c->state == WAIT_USER)
		return 0;
	if (c->drain_now || (c->mode == 2 && c->state == RUN && can_get(c)))
		return 1;
	if (c->stopped || !v4l2_m2m_num_src_bufs_ready(m))
		return 0;
	return c->state == HEADER || c->mode || can_get(c);
}

static const struct v4l2_m2m_ops dec_m2m_ops = { .device_run = dec_run, .job_ready = dec_ready };

/* ---- queues ---- */

static int dec_queue_setup(struct vb2_queue *q, unsigned int *n, unsigned int *planes, unsigned int sizes[], struct device *d[])
{
	struct dec_ctx *c = vb2_get_drv_priv(q);
	bool cap = V4L2_TYPE_IS_CAPTURE(q->type);
	u32 size = cap ? total(c) : c->in_size;

	if (*planes && (*planes != 1 || sizes[0] < size))
		return -EINVAL;
	if (cap && !vb2_get_num_buffers(q)) {	/* the stream may turn out to be different while the user is still at it */
		c->bufs.fourcc = out_now(c);
		c->bufs.w = c->fmt.crop_w;
		c->bufs.h = c->fmt.crop_h;
		c->bufs.size = size;
	}
	if (*planes)
		return 0;
	if (cap)
		*n = max(*n, 2);
	*planes = 1;
	sizes[0] = size;
	return 0;
}

static int dec_buf_out_validate(struct vb2_buffer *vb)
{
	to_vb2_v4l2_buffer(vb)->field = V4L2_FIELD_NONE;
	return 0;
}

static int dec_buf_prepare(struct vb2_buffer *vb)
{
	struct dec_ctx *c = vb2_get_drv_priv(vb->vb2_queue);

	if (vb->planes[0].data_offset)
		return -EINVAL;
	if (V4L2_TYPE_IS_CAPTURE(vb->type) && vb2_plane_size(vb, 0) < c->bufs.size)
		return -EINVAL;
	return V4L2_TYPE_IS_CAPTURE(vb->type) ? 0 : vc_buf_map(vb);		/* VCP does not see the user's pictures */
}

static void dec_buf_queue(struct vb2_buffer *vb)
{
	struct dec_ctx *c = vb2_get_drv_priv(vb->vb2_queue);
	struct vb2_v4l2_buffer *b = to_vb2_v4l2_buffer(vb);
	struct vc_buf *v = to_vc(vb);

	if (V4L2_TYPE_IS_OUTPUT(vb->type)) {
		v->in_vcp = false;
		v4l2_m2m_buf_queue(c->fh.m2m_ctx, b);
		return;
	}
	mutex_lock(&c->list_lock);
	if (c->want_last) {
		c->want_last = false;
		vb2_set_plane_payload(vb, 0, 0);
		show(c, b, true, false);
	} else {
		v4l2_m2m_buf_queue(c->fh.m2m_ctx, b);
		if (!list_empty(&c->ready))
			queue_work(vc.copy_wq, &c->copy);
	}
	mutex_unlock(&c->list_lock);
}

static void drain_off(struct dec_ctx *c)
{
	c->stopped = c->drain_now = c->want_last = c->last_wanted = false;
	c->drain_after = NULL;
}

static int dec_start(struct vb2_queue *q, unsigned int count)
{
	struct dec_ctx *c = vb2_get_drv_priv(q);
	struct vb2_v4l2_buffer *b;
	int ret = 0;

	c->seq[V4L2_TYPE_IS_CAPTURE(q->type)] = 0;
	if (V4L2_TYPE_IS_OUTPUT(q->type)) {
		drain_off(c);
		c->failed = false;
		if (!c->in)
			ret = decoder_open(c);
		if (ret)
			while ((b = v4l2_m2m_src_buf_remove(c->fh.m2m_ctx)))
				v4l2_m2m_buf_done(b, VB2_BUF_STATE_QUEUED);
		return ret;
	}
	c->stopped = false;
	mutex_lock(&c->list_lock);
	c->cap_on = true;
	mutex_unlock(&c->list_lock);
	if (c->state == WAIT_USER && fits(c))	/* otherwise the user has yet to react to the event */
		c->state = RUN;
	return 0;
}

static void dec_stop(struct vb2_queue *q)
{
	struct dec_ctx *c = vb2_get_drv_priv(q);
	struct vb2_buffer *vb;
	struct vb2_v4l2_buffer *b;
	bool out = V4L2_TYPE_IS_OUTPUT(q->type);

	/* no job runs any more */
	if (!out) {
		mutex_lock(&c->list_lock);
		c->cap_on = false;
		mutex_unlock(&c->list_lock);
		cancel_work_sync(&c->copy);
	}
	/*
	 * Between a new size and its first picture there is nothing to flush, but the key picture read already would be lost.
	 * In mode 2 VCP still has pictures of the old size.
	 */
	if (c->in && !c->failed && c->state != HEADER && (out || c->state != WAIT_USER || c->mode == 2)) {
		if (c->mode == 2)
			give_picture(c, -1);
		reset(c, FLUSH);
	}
	mutex_lock(&c->list_lock);
	take_back(c);
	if (out) {
		drain_off(c);
	} else {
		forget_ready(c);
		if (c->with_last == &new_size)		/* the user did not wait for the last buffer */
			v4l2_event_queue_fh(&c->fh, &new_size);
		c->with_last = NULL;
		c->want_last = c->last_wanted = false;
	}
	while ((b = out ? v4l2_m2m_src_buf_remove(c->fh.m2m_ctx) : v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx)))
		;
	for (int i = 0; i < q->max_num_buffers; i++) {	/* also those that are still with VCP */
		vb = vb2_get_buffer(q, i);
		if (!vb)
			continue;
		to_vc(vb)->in_vcp = false;
		if (vb->state == VB2_BUF_STATE_ACTIVE)
			vb2_buffer_done(vb, VB2_BUF_STATE_ERROR);
	}
	mutex_unlock(&c->list_lock);
}

static int dec_buf_init(struct vb2_buffer *vb)
{
	return V4L2_TYPE_IS_CAPTURE(vb->type) ? 0 : vc_buf_init(vb);
}

static const struct vb2_ops dec_vb2_ops = {
	.queue_setup = dec_queue_setup,
	.buf_init = dec_buf_init,
	.buf_cleanup = vc_buf_cleanup,
	.buf_out_validate = dec_buf_out_validate,
	.buf_prepare = dec_buf_prepare,
	.buf_queue = dec_buf_queue,
	.start_streaming = dec_start,
	.stop_streaming = dec_stop,
};

/* ---- ioctls ---- */

static bool firmware_has(u32 fourcc)
{
	int i;

	if (!asked_caps)
		return true;
	for (i = 0; i < 128; i++)
		if (known[i * 4] == (fourcc == V4L2_PIX_FMT_AV1 ? v4l2_fourcc('A', 'V', '1', '0') : fourcc))
			return true;
	return false;
}

static const struct coded *find_coded(u32 fourcc)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(codeds); i++)
		if (codeds[i].fourcc == fourcc && firmware_has(fourcc))
			return &codeds[i];
	return NULL;
}

static int enum_coded(struct file *f, void *p, struct v4l2_fmtdesc *d)
{
	int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(codeds); i++)
		if (firmware_has(codeds[i].fourcc) && n++ == d->index) {
			d->pixelformat = codeds[i].fourcc;
			d->flags = V4L2_FMT_FLAG_COMPRESSED | V4L2_FMT_FLAG_DYN_RESOLUTION;
			return 0;
		}
	return -EINVAL;
}

static int enum_pic(struct file *f, void *p, struct v4l2_fmtdesc *d)
{
	bool ten = deep(to_ctx(f)->fmt.fourcc);

	if (d->index > ten)
		return -EINVAL;
	d->pixelformat = ten && !d->index ? V4L2_PIX_FMT_P010 : V4L2_PIX_FMT_NV12;	/* as deep as the stream first */
	return 0;
}

static int get_fmt(struct dec_ctx *c, struct v4l2_format *f, bool eight)
{
	u32 fourcc = out_fourcc(c->fmt.fourcc, eight);
	struct v4l2_pix_format_mplane *p = &f->fmt.pix_mp;
	bool out = V4L2_TYPE_IS_OUTPUT(f->type);

	memset(p->reserved, 0, sizeof(p->reserved));
	memset(p->plane_fmt[0].reserved, 0, sizeof(p->plane_fmt[0].reserved));
	p->num_planes = 1;
	p->flags = 0;
	p->field = V4L2_FIELD_NONE;
	p->colorspace = c->colorspace;
	p->xfer_func = c->xfer;
	p->ycbcr_enc = c->ycbcr;
	p->quantization = c->quant;
	p->width = out ? c->w : c->fmt.crop_w;
	p->height = out ? c->h : c->fmt.crop_h;
	p->pixelformat = out ? c->coded->fourcc : fourcc;
	p->plane_fmt[0].bytesperline = out ? 0 : out_line(fourcc, c->fmt.crop_w);
	p->plane_fmt[0].sizeimage = out ? c->in_size : out_total(fourcc, c->fmt.crop_w, c->fmt.crop_h);
	return 0;
}

static int dec_g_fmt(struct file *file, void *priv, struct v4l2_format *f) { return get_fmt(to_ctx(file), f, to_ctx(file)->eight); }

static u32 in_size(u32 want, u32 w, u32 h)
{
	return ALIGN(clamp(want, max(SZ_1M, w * h / 2), SZ_64M), SZ_4K);
}

static int dec_try_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct v4l2_pix_format_mplane *p = &f->fmt.pix_mp, q = *p;

	get_fmt(to_ctx(file), f, q.pixelformat == V4L2_PIX_FMT_NV12);
	if (V4L2_TYPE_IS_CAPTURE(f->type))
		return 0;
	p->pixelformat = find_coded(q.pixelformat) ? q.pixelformat : V4L2_PIX_FMT_H264;
	p->width = clamp(q.width, 64u, 8192u);
	p->height = clamp(q.height, 64u, 8192u);
	p->plane_fmt[0].sizeimage = in_size(q.plane_fmt[0].sizeimage, p->width, p->height);
	p->colorspace = q.colorspace;
	p->xfer_func = q.xfer_func;
	p->ycbcr_enc = q.ycbcr_enc;
	p->quantization = q.quantization;
	return 0;
}

static int dec_s_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct dec_ctx *c = to_ctx(file);
	struct v4l2_pix_format_mplane *p = &f->fmt.pix_mp;

	if (vb2_is_busy(v4l2_m2m_get_vq(c->fh.m2m_ctx, f->type)))
		return -EBUSY;
	if (V4L2_TYPE_IS_CAPTURE(f->type)) {
		c->eight = p->pixelformat == V4L2_PIX_FMT_NV12;
		return dec_g_fmt(file, priv, f);
	}
	dec_try_fmt(file, priv, f);
	if (c->in && c->coded->fourcc != p->pixelformat) {
		if (vb2_is_busy(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx)))
			return -EBUSY;
		decoder_close(c);
	}
	c->coded = find_coded(p->pixelformat) ?: c->coded;
	c->w = p->width;
	c->h = p->height;
	c->in_size = p->plane_fmt[0].sizeimage;
	c->colorspace = p->colorspace;
	c->xfer = p->xfer_func;
	c->ycbcr = p->ycbcr_enc;
	c->quant = p->quantization;
	if (!c->in && !vb2_is_busy(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx))) {	/* a guess, until the stream tells */
		c->fmt.crop_x = c->fmt.crop_y = 0;
		c->fmt.crop_w = c->w;
		c->fmt.crop_h = c->h;
		c->fmt.w = ALIGN(c->w, 64);
		c->fmt.h = ALIGN(c->h, 64);
		c->fmt.size[0] = c->fmt.w * c->fmt.h;
		c->fmt.size[1] = c->fmt.size[0] / 2;
	}
	return 0;
}

static int dec_g_selection(struct file *file, void *priv, struct v4l2_selection *s)
{
	struct dec_ctx *c = to_ctx(file);

	if (s->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
		return -EINVAL;
	switch (s->target) {
	case V4L2_SEL_TGT_COMPOSE:
	case V4L2_SEL_TGT_COMPOSE_DEFAULT:
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_COMPOSE_BOUNDS:
	case V4L2_SEL_TGT_COMPOSE_PADDED:
		s->r = (struct v4l2_rect){ 0, 0, c->fmt.crop_w, c->fmt.crop_h };	/* the rest is not copied */
		return 0;
	}
	return -EINVAL;
}

static int dec_framesizes(struct file *file, void *priv, struct v4l2_frmsizeenum *s)
{
	if (s->index || !find_coded(s->pixel_format))
		return -EINVAL;
	s->type = V4L2_FRMSIZE_TYPE_CONTINUOUS;
	s->stepwise = (struct v4l2_frmsize_stepwise){ 64, 8192, 1, 64, 8192, 1 };
	return 0;
}

static int dec_cmd(struct file *file, void *priv, struct v4l2_decoder_cmd *dc)
{
	struct dec_ctx *c = to_ctx(file);
	struct v4l2_m2m_ctx *m = c->fh.m2m_ctx;
	int ret = v4l2_m2m_ioctl_try_decoder_cmd(file, priv, dc);

	if (ret)
		return ret;
	if (!vb2_is_streaming(v4l2_m2m_get_src_vq(m)))
		return 0;
	mutex_lock(&c->lock);			/* queues stay as they are */
	if (dc->cmd == V4L2_DEC_CMD_STOP) {
		if (c->drain_now || c->drain_after || c->want_last || c->last_wanted) {
			ret = -EBUSY;
		} else if (!c->stopped) {
			c->drain_after = v4l2_m2m_last_src_buf(m);
			c->drain_now = !c->drain_after;
			/* the worker may have taken that one off in between */
			if (c->drain_after && !v4l2_m2m_num_src_bufs_ready(m) && xchg(&c->drain_after, NULL))
				c->drain_now = true;
		}
	} else {
		if (c->drain_now || c->drain_after || c->last_wanted) {
			ret = -EBUSY;
		} else {
			c->stopped = c->want_last = false;
			vb2_clear_last_buffer_dequeued(v4l2_m2m_get_dst_vq(m));
			if (c->state == WAIT_USER && vb2_is_streaming(v4l2_m2m_get_dst_vq(m)))
				c->state = RUN;		/* the buffers it has will do */
		}
	}
	mutex_unlock(&c->lock);
	v4l2_m2m_try_schedule(m);
	return ret;
}

static int subscribe(struct v4l2_fh *fh, const struct v4l2_event_subscription *sub)
{
	if (sub->type == V4L2_EVENT_EOS)
		return v4l2_event_subscribe(fh, sub, 2, NULL);
	if (sub->type == V4L2_EVENT_SOURCE_CHANGE)
		return v4l2_src_change_event_subscribe(fh, sub);
	return v4l2_ctrl_subscribe_event(fh, sub);
}

/*
 * Mesa 26.3 reads NV12 pictures as zeros on the Mali-G1 when they are imported as one image (GTK does that: a green picture), also
 * out of memory that is not ours. Without sharing, players copy each picture and it looks right.
 */
static int dec_expbuf(struct file *file, void *priv, struct v4l2_exportbuffer *e)
{
	return share || V4L2_TYPE_IS_OUTPUT(e->type) ? v4l2_m2m_ioctl_expbuf(file, priv, e) : -ENOTTY;
}

static const struct v4l2_ioctl_ops dec_ioctl_ops = {
	.vidioc_querycap = vc_querycap,
	.vidioc_enum_fmt_vid_out = enum_coded,
	.vidioc_enum_fmt_vid_cap = enum_pic,
	.vidioc_g_fmt_vid_out_mplane = dec_g_fmt,
	.vidioc_g_fmt_vid_cap_mplane = dec_g_fmt,
	.vidioc_try_fmt_vid_out_mplane = dec_try_fmt,
	.vidioc_try_fmt_vid_cap_mplane = dec_try_fmt,
	.vidioc_s_fmt_vid_out_mplane = dec_s_fmt,
	.vidioc_s_fmt_vid_cap_mplane = dec_s_fmt,
	.vidioc_g_selection = dec_g_selection,
	.vidioc_enum_framesizes = dec_framesizes,
	.vidioc_reqbufs = v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf = v4l2_m2m_ioctl_querybuf,
	.vidioc_qbuf = v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf = v4l2_m2m_ioctl_dqbuf,
	.vidioc_prepare_buf = v4l2_m2m_ioctl_prepare_buf,
	.vidioc_create_bufs = v4l2_m2m_ioctl_create_bufs,
	.vidioc_remove_bufs = v4l2_m2m_ioctl_remove_bufs,
	.vidioc_expbuf = dec_expbuf,
	.vidioc_streamon = v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff = v4l2_m2m_ioctl_streamoff,
	.vidioc_try_decoder_cmd = v4l2_m2m_ioctl_try_decoder_cmd,
	.vidioc_decoder_cmd = dec_cmd,
	.vidioc_subscribe_event = subscribe,
	.vidioc_unsubscribe_event = v4l2_event_unsubscribe,
};

static int dec_queue_init(void *priv, struct vb2_queue *src, struct vb2_queue *dst)
{
	struct dec_ctx *c = priv;

	return vc_queue_init(src, c, &dec_vb2_ops, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, &c->lock) ?:
	       vc_queue_init(dst, c, &dec_vb2_ops, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, &c->lock);
}

static void ask_caps(void)
{
	static u32 sizes[128 * 10];
	int i;

	if (asked_caps || vc_query(0, known, sizeof(known)))
		return;
	for (i = 0; i < 128; i++)
		if (known[i * 4])
			v4l2_info(&vc.v4l2, "firmware knows %.4s type %u planes %u\n", (char *)&known[i * 4], known[i * 4 + 1],
				  known[i * 4 + 2]);
	asked_caps = true;
	if (vc_query(1, sizes, sizeof(sizes)))
		return;
	for (i = 0; i < 128; i++)
		if (sizes[i * 10])
			v4l2_info(&vc.v4l2, "sizes %.4s: %*ph\n", (char *)&sizes[i * 10], 36, &sizes[i * 10 + 1]);
}

static int dec_open(struct file *file)
{
	struct dec_ctx *c = kzalloc(sizeof(*c), GFP_KERNEL);
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
	struct v4l2_ctrl_handler *h;
	int ret;

	if (!c)
		return -ENOMEM;
	mutex_lock(&vc.lock);
	ask_caps();
	mutex_unlock(&vc.lock);
	h = &c->ctrls;
	v4l2_fh_init(&c->fh, vc.vfd[1]);
	mutex_init(&c->lock);
	mutex_init(&c->list_lock);
	init_waitqueue_head(&c->wq);
	INIT_WORK(&c->work, dec_work);
	INIT_WORK(&c->copy, copy_work);
	INIT_LIST_HEAD(&c->ready);
	for (int i = 0; i < PICS; i++)
		INIT_LIST_HEAD(&c->pics[i].list);
	c->coded = &codeds[0];
	c->fmt.fourcc = V4L2_PIX_FMT_NV12;
	c->fmt.dpb = 1;
	v4l2_ctrl_handler_init(h, 3);
	c->c_min = v4l2_ctrl_new_std(h, NULL, V4L2_CID_MIN_BUFFERS_FOR_CAPTURE, 2, 32, 1, 2);
	v4l2_ctrl_new_std_menu(h, NULL, V4L2_CID_MPEG_VIDEO_H264_PROFILE, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH,
			       BIT(V4L2_MPEG_VIDEO_H264_PROFILE_EXTENDED), V4L2_MPEG_VIDEO_H264_PROFILE_HIGH);
	v4l2_ctrl_new_std_menu(h, NULL, V4L2_CID_MPEG_VIDEO_HEVC_PROFILE, V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN_10,
			       0, V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN);
	ret = h->error;
	if (ret)
		goto fail;
	c->fh.ctrl_handler = h;
	c->fh.m2m_ctx = v4l2_m2m_ctx_init(vc.m2m[1], c, dec_queue_init);
	if (IS_ERR(c->fh.m2m_ctx)) {
		ret = PTR_ERR(c->fh.m2m_ctx);
		goto fail;
	}
	/* dec_ready decides; the header is read before there are buffers for pictures */
	c->fh.m2m_ctx->ignore_cap_streaming = true;
	v4l2_m2m_set_src_buffered(c->fh.m2m_ctx, true);
	v4l2_m2m_set_dst_buffered(c->fh.m2m_ctx, true);
	v4l2_fh_add(&c->fh, file);
	f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	f.fmt.pix_mp.width = 1280;
	f.fmt.pix_mp.height = 720;
	f.fmt.pix_mp.colorspace = V4L2_COLORSPACE_REC709;
	dec_s_fmt(file, NULL, &f);
	return 0;
fail:
	v4l2_ctrl_handler_free(h);
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return ret;
}

static int dec_release(struct file *file)
{
	struct dec_ctx *c = to_ctx(file);

	v4l2_m2m_ctx_release(c->fh.m2m_ctx);
	cancel_work_sync(&c->copy);
	decoder_close(c);
	for (int i = 0; i < PICS; i++)
		pic_drop(&c->pics[i]);
	v4l2_ctrl_handler_free(&c->ctrls);
	v4l2_fh_del(&c->fh, file);
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return 0;
}

static const struct v4l2_file_operations dec_fops = {
	.owner = THIS_MODULE,
	.open = dec_open,
	.release = dec_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

int vc_dec_register(void)
{
	struct video_device *v = video_device_alloc();
	int ret;

	if (!v)
		return -ENOMEM;
	vc.m2m[1] = v4l2_m2m_init(&dec_m2m_ops);
	if (IS_ERR(vc.m2m[1])) {
		ret = PTR_ERR(vc.m2m[1]);
		vc.m2m[1] = NULL;
		video_device_release(v);
		return ret;
	}
	strscpy(v->name, "MT6993 video decoder", sizeof(v->name));
	v->fops = &dec_fops;
	v->ioctl_ops = &dec_ioctl_ops;
	v->release = video_device_release;
	v->lock = &vc.lock;
	v->v4l2_dev = &vc.v4l2;
	v->vfl_dir = VFL_DIR_M2M;
	v->device_caps = V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING;
	vc.vfd[1] = v;
	ret = video_register_device(v, VFL_TYPE_VIDEO, -1);
	if (ret) {
		video_device_release(v);
		vc.vfd[1] = NULL;
		v4l2_m2m_release(vc.m2m[1]);
		vc.m2m[1] = NULL;
		return ret;
	}
	v4l2_info(&vc.v4l2, "decoder: /dev/video%d\n", v->num);
	return 0;
}
