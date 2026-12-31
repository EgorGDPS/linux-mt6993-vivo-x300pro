// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 video encoder (V4L2 stateful). One picture in, one piece of stream out; VCP keeps the reference pictures itself.
 * Offsets are those of struct venc_vsi in the phone's firmware.
 */
#include "vcodec.h"

#define PLACES		64		/* finished outputs come back in a ring */
#define RING_BS		576		/* u64: our name for the output */
#define RING_SIZE	1600		/* u32 */
#define RING_KEY	1856		/* u32 */
#define RING_READ	2112
#define RING_WRITE	2116
#define RING_COUNT	2120		/* both sides change it, so it can be wrong; the places are right */
#define HDR_MAX		512
#define HDR_ROOM	4096
#define MIN_SIZE	128
#define MAX_SIZE	4096
#define MAX_AREA	(4096 * 2304)

#define OUT_SIZE(w, h)	max(SZ_256K, (w) * (h) * 3 / 4)

enum { P_ALL = 0, P_KEY = 1, P_BITRATE = 2, P_FPS = 3, P_DVFS = 35 };
enum { M_HEADER = 2, M_FRAME = 3 };

static const struct raw { u32 fourcc; u8 id; } raws[] = {
	{ V4L2_PIX_FMT_NV12, 6 }, { V4L2_PIX_FMT_NV21, 7 }, { V4L2_PIX_FMT_YUV420, 3 },
};
static const struct coded { u32 fourcc; u8 codec; } codeds[] = {
	{ V4L2_PIX_FMT_H264, 13 }, { V4L2_PIX_FMT_HEVC, 14 },
};

struct enc_ctx {
	struct v4l2_fh fh;
	struct v4l2_ctrl_handler ctrls;
	struct mutex lock;
	struct work_struct work;
	const struct raw *raw;
	const struct coded *coded;
	u32 w, h, stride, crop_w, crop_h, out_size;
	u32 colorspace, xfer, ycbcr, quant;
	struct v4l2_fract tpf;
	u32 seq[2];

	struct vc_inst *in;
	bool failed;
	u8 hdr[HDR_MAX];
	u32 hdr_len, pictures;
	struct mutex ring_lock;
	wait_queue_head_t wq;
	u64 want;			/* the output being waited for; 0 = come */
	u32 got_size, got_key;
	atomic_t key_now, new_rate, new_fps;
	struct v4l2_ctrl *c_rate, *c_mode, *c_gop, *c_profile, *c_level, *c_hprofile, *c_hlevel, *c_repeat;
};

static struct enc_ctx *to_ctx(struct file *file) { return container_of(file_to_v4l2_fh(file), struct enc_ctx, fh); }

static const struct v4l2_event eos = { .type = V4L2_EVENT_EOS };

static u32 fps(struct enc_ctx *c)
{
	return clamp(DIV_ROUND_CLOSEST(c->tpf.denominator, max(c->tpf.numerator, 1u)), 1u, 240u);
}

/* takes finished outputs off the ring */
static void ring(void *priv)
{
	struct enc_ctx *c = priv;
	u32 i, w, n = 0;

	mutex_lock(&c->ring_lock);
	while (c->in && c->in->vsi && (i = get32(c->in, RING_READ)) < PLACES && (w = get32(c->in, RING_WRITE)) < PLACES && i != w && n++ < PLACES) {
		rmb();
		if (get64(c->in, RING_BS + i * 8) == c->want) {
			c->got_size = get32(c->in, RING_SIZE + i * 4);
			c->got_key = get32(c->in, RING_KEY + i * 4);
			c->want = 0;
		} else {
			dbg(0, "unexpected output %llx\n", get64(c->in, RING_BS + i * 8));
		}
		i = (i + 1) % PLACES;
		set32(c->in, RING_READ, i);
		set32(c->in, RING_COUNT, (get32(c->in, RING_WRITE) - i) % PLACES);
		wmb();
	}
	if (c->in && c->in->vsi)
		c->in->vsi[2884] = 0;
	mutex_unlock(&c->ring_lock);
	wake_up(&c->wq);
}

/* one order and its output; the length or an error */
static int order(struct enc_ctx *c, int mode, u64 pic, u64 out, u32 room)
{
	struct { u32 in_size[3], room, in_offset[3]; u8 planes, mode, pad[2]; u32 more[4]; } m = { .room = room, .mode = mode };
	u32 y = c->stride * c->h;
	u64 a[3] = { pic, pic + y, pic + y + y / 4 }, name = 0x100000 + ++c->pictures;
	ktime_t end;
	int i, ret;

	if (pic) {
		m.planes = c->raw->fourcc == V4L2_PIX_FMT_YUV420 ? 3 : 2;
		m.in_size[0] = y;
		m.in_size[1] = m.planes == 3 ? y / 4 : y / 2;
		m.in_size[2] = m.planes == 3 ? y / 4 : 0;
	}
	for (i = 0; i < 3; i++) {
		set64(c->in, 2656 + i * 8, i < m.planes ? a[i] : 0);
		set64(c->in, 2816 + i * 8, i < m.planes ? a[i] : 0);
	}
	set64(c->in, 2640, out);
	set64(c->in, 2840, out);
	set64(c->in, 2784, name);
	set64(c->in, 2792, pic ? name : 0);
	mutex_lock(&c->ring_lock);
	c->want = name;
	mutex_unlock(&c->ring_lock);
	wmb();
	ret = vc_cmd(c->in, VCP_VENC, 0x1002, &m, 64);
	if (ret)
		return ret;
	vcp_busy(true);
	for (end = ktime_add_ms(ktime_get(), 3000); ; ) {
		ring(c);			/* the header comes without a message */
		if (!READ_ONCE(c->want))
			break;
		if (ktime_after(ktime_get(), end)) {
			c->in->dead = true;	/* closing it with a picture under way would crash VCP */
			vcp_dump("picture not finished");
			ret = -ETIMEDOUT;
			break;
		}
		wait_event_timeout(c->wq, !READ_ONCE(c->want), msecs_to_jiffies(4));
	}
	vcp_busy(false);
	return ret ?: c->got_size <= room ? c->got_size : -EOVERFLOW;
}

static u32 h264_level(struct enc_ctx *c)
{
	static const struct { u8 level; u32 mbs, rate; } t[] = {	/* H.264 table A-1 */
		{ V4L2_MPEG_VIDEO_H264_LEVEL_3_0, 1620, 40500 }, { V4L2_MPEG_VIDEO_H264_LEVEL_3_1, 3600, 108000 },
		{ V4L2_MPEG_VIDEO_H264_LEVEL_3_2, 5120, 216000 }, { V4L2_MPEG_VIDEO_H264_LEVEL_4_0, 8192, 245760 },
		{ V4L2_MPEG_VIDEO_H264_LEVEL_4_2, 8704, 522240 }, { V4L2_MPEG_VIDEO_H264_LEVEL_5_0, 22080, 589824 },
		{ V4L2_MPEG_VIDEO_H264_LEVEL_5_1, 36864, 983040 }, { V4L2_MPEG_VIDEO_H264_LEVEL_5_2, 36864, 2073600 },
	};
	u32 mbs = DIV_ROUND_UP(c->crop_w, 16) * DIV_ROUND_UP(c->crop_h, 16);
	int i;

	for (i = 0; i < ARRAY_SIZE(t) - 1; i++)
		if (mbs <= t[i].mbs && mbs * fps(c) <= t[i].rate)
			break;
	return max_t(u32, t[i].level, c->c_level->val);
}

/* main tier, as venc_h265_get_level numbers them */
static u32 hevc_level(struct enc_ctx *c)
{
	static const u8 id[] = { 2, 8, 10, 13, 15, 18, 20, 23, 25, 27, 29, 31, 33 };
	static const struct { u32 area, rate; } t[] = {
		{ 36864, 552960 }, { 122880, 3686400 }, { 245760, 7372800 }, { 552960, 16588800 }, { 983040, 33177600 },
		{ 2228224, 66846720 }, { 2228224, 133693440 }, { 8912896, 267386880 }, { 8912896, 534773760 }, { 8912896, 1069547520 },
		{ 35651584, 1069547520 }, { 35651584, 2139095040 }, { 35651584, 4278190080 },
	};
	u32 area = c->crop_w * c->crop_h;
	int i;

	for (i = 0; i < ARRAY_SIZE(t) - 1; i++)
		if (area <= t[i].area && (u64)area * fps(c) <= t[i].rate)
			break;
	return id[clamp(max(i, c->c_hlevel->val), 0, 12)];
}

static int encoder_open(struct enc_ctx *c)
{
	struct vc_inst *in = vc_open(true, c->coded->codec, ring, c);
	bool avc = c->coded->fourcc == V4L2_PIX_FMT_H264;
	int i, ret;

	if (IS_ERR(in))
		return PTR_ERR(in);
	set32(in, 0, c->raw->id);
	set32(in, 4, c->c_rate->val);
	set32(in, 8, c->crop_w); set32(in, 12, c->crop_h);
	set32(in, 16, c->stride); set32(in, 20, ALIGN(c->h, 16));
	set32(in, 24, c->c_gop->val); set32(in, 28, c->c_gop->val);	/* distance of I pictures and of points to start at */
	set32(in, 32, fps(c));
	set32(in, 36, avc ? c->c_profile->val : 1);
	set32(in, 40, avc ? h264_level(c) : hevc_level(c));
	set32(in, 52, fps(c));					/* for the choice of its clock */
	/* 60, header before every key picture, stays off: VCP writes it through its cache, over the start of the picture. We do it. */
	set32(in, 60, 0);
	set32(in, 64, c->c_mode->val);
	set32(in, 84, c->crop_w); set32(in, 88, c->crop_h);
	set32(in, 200, 1); set32(in, 208, c->coded->fourcc);
	/* "choose yourself", as the phone's mtk-vcodec-enc.ko has it (venc_vcp_set_param, ctrls_setup) */
	set32(in, 100, 51); set32(in, 104, 51); set32(in, 108, 51);
	for (i = 128; i <= 144; i += 4)
		set32(in, i, -1);
	for (i = 348; i <= 368; i += 4)
		set32(in, i, -1);
	set32(in, 372, 99); set32(in, 376, 99);
	for (i = 380; i <= 444; i += 4)
		set32(in, i, -1);
	set32(in, 480, -1); set32(in, 484, -1);
	set32(in, 2968, -1); set32(in, 2972, 0);
	wmb();
	ret = vc_param(in, P_ALL, 0, 0, 0);
	if (!ret && dvfs) {
		ret = vc_param(in, P_DVFS, 1, 0, 0);		/* start */
		dbg(1, "clock wanted: %u\n", get32(in, 212));
	}
	if (ret) {
		vc_close(in);
		return ret;
	}
	atomic_set(&c->key_now, 0);
	atomic_set(&c->new_rate, 0);
	atomic_set(&c->new_fps, 0);
	c->hdr_len = 0;
	mutex_lock(&c->ring_lock);
	c->in = in;
	mutex_unlock(&c->ring_lock);
	return 0;
}

static void encoder_close(struct enc_ctx *c)
{
	struct vc_inst *in;

	mutex_lock(&c->ring_lock);
	in = c->in;
	c->in = NULL;
	mutex_unlock(&c->ring_lock);
	if (!in)
		return;
	if (dvfs)
		vc_param(in, P_DVFS, 1, 4, 0);			/* end */
	vc_close(in);
}

static bool starts_with_header(struct enc_ctx *c, const u8 *p)
{
	if (p[0] || p[1])
		return false;
	p += p[2] ? 3 : 4;
	return c->coded->fourcc == V4L2_PIX_FMT_H264 ? (p[0] & 31) == 7 : (p[0] >> 1 & 63) == 32;
}

static DEFINE_IDA(hdr_slots);

static int encode(struct enc_ctx *c, struct vb2_v4l2_buffer *src, struct vb2_v4l2_buffer *dst)
{
	struct sg_table *sgt = vb2_dma_sg_plane_desc(&dst->vb2_buf, 0);
	struct vc_buf *in = to_vc(&src->vb2_buf), *out = to_vc(&dst->vb2_buf);
	u32 room = round_down(vb2_plane_size(&dst->vb2_buf, 0) - HDR_MAX, 128);
	struct device *dev = &vc.pdev->dev;
	bool first = !c->hdr_len;
	u8 *va = vb2_plane_vaddr(&dst->vb2_buf, 0);
	int n;

	if (!c->in) {
		n = encoder_open(c);
		if (n)
			return n;
	}
	if (first) {
		int slot = ida_alloc_max(&hdr_slots, 63, GFP_KERNEL);	/* uncached, and not where the picture comes to */
		u32 at = SHM_HDR + slot * HDR_ROOM;

		if (slot < 0)
			return slot;
		n = order(c, M_HEADER, 0, vcp_shm_iova() + at, HDR_ROOM);
		if (n >= 8 && n <= HDR_MAX)
			memcpy(c->hdr, vcp_shm(at), n);
		if (!c->in->dead)			/* else it may still write there */
			ida_free(&hdr_slots, slot);
		if (n < 0)
			return n;
		if (n < 8 || n > HDR_MAX)
			return -EPROTO;
		c->hdr_len = n;
	}
	if (atomic_xchg(&c->new_rate, 0))
		vc_param(c->in, P_BITRATE, 1, c->c_rate->val, 0);
	if (atomic_xchg(&c->new_fps, 0))
		vc_param(c->in, P_FPS, 1, fps(c), 0);
	if (atomic_xchg(&c->key_now, 0) && !first)
		vc_param(c->in, P_KEY, 0, 0, 0);
	n = order(c, M_FRAME, in->iova, out->iova, room);
	if (n < 0)
		return n;
	if ((first || (c->got_key && c->c_repeat->val)) && n > 8) {
		if (!va)
			return -ENOMEM;
		dma_sync_sgtable_for_cpu(dev, sgt, DMA_FROM_DEVICE);
		if (!starts_with_header(c, va)) {
			memmove(va + c->hdr_len, va, n);
			memcpy(va, c->hdr, c->hdr_len);
			n += c->hdr_len;
		}
		dma_sync_sgtable_for_device(dev, sgt, DMA_BIDIRECTIONAL);	/* out of the caches: they get dropped later */
	}
	vb2_set_plane_payload(&dst->vb2_buf, 0, n);
	dst->flags &= ~(V4L2_BUF_FLAG_KEYFRAME | V4L2_BUF_FLAG_PFRAME | V4L2_BUF_FLAG_BFRAME);
	dst->flags |= first || c->got_key ? V4L2_BUF_FLAG_KEYFRAME : V4L2_BUF_FLAG_PFRAME;
	return 0;
}

static void enc_work(struct work_struct *work)
{
	struct enc_ctx *c = container_of(work, struct enc_ctx, work);
	struct v4l2_m2m_ctx *m = c->fh.m2m_ctx;
	struct vb2_v4l2_buffer *src = v4l2_m2m_next_src_buf(m), *dst = v4l2_m2m_next_dst_buf(m);
	enum vb2_buffer_state state = VB2_BUF_STATE_DONE;
	u32 kind;
	bool last;

	if (!src || !dst)
		goto out;
	if (c->failed || encode(c, src, dst)) {
		if (!c->failed)
			v4l2_err(&vc.v4l2, "encoding failed\n");
		c->failed = true;
		state = VB2_BUF_STATE_ERROR;
		vb2_set_plane_payload(&dst->vb2_buf, 0, 0);
	}
	last = v4l2_m2m_is_last_draining_src_buf(m, src);
	v4l2_m2m_src_buf_remove(m);
	v4l2_m2m_dst_buf_remove(m);
	kind = dst->flags & (V4L2_BUF_FLAG_KEYFRAME | V4L2_BUF_FLAG_PFRAME | V4L2_BUF_FLAG_BFRAME);
	v4l2_m2m_buf_copy_metadata(src, dst);
	dst->flags &= ~(V4L2_BUF_FLAG_KEYFRAME | V4L2_BUF_FLAG_PFRAME | V4L2_BUF_FLAG_BFRAME);
	dst->flags |= kind;
	dst->field = V4L2_FIELD_NONE;
	src->sequence = c->seq[0]++;
	dst->sequence = c->seq[1]++;
	if (last) {
		dst->flags |= V4L2_BUF_FLAG_LAST;
		v4l2_m2m_mark_stopped(m);
	}
	v4l2_m2m_buf_done(src, state);
	v4l2_m2m_buf_done(dst, state);
	if (last)		/* not earlier: ffmpeg stops reading at once */
		v4l2_event_queue_fh(&c->fh, &eos);
out:
	v4l2_m2m_job_finish(vc.m2m[0], m);
}

static void enc_run(void *priv)
{
	struct enc_ctx *c = priv;

	queue_work(vc.wq[0], &c->work);
}

static const struct v4l2_m2m_ops enc_m2m_ops = { .device_run = enc_run };

/* ---- queues ---- */

static u32 raw_size(struct enc_ctx *c) { return c->stride * c->h * 3 / 2; }

static int enc_queue_setup(struct vb2_queue *q, unsigned int *n, unsigned int *planes, unsigned int sizes[], struct device *d[])
{
	struct enc_ctx *c = vb2_get_drv_priv(q);
	u32 size = V4L2_TYPE_IS_OUTPUT(q->type) ? raw_size(c) : c->out_size;

	if (*planes)
		return *planes != 1 || sizes[0] < size ? -EINVAL : 0;
	*planes = 1;
	sizes[0] = size;
	return 0;
}

static int enc_buf_out_validate(struct vb2_buffer *vb)
{
	to_vb2_v4l2_buffer(vb)->field = V4L2_FIELD_NONE;
	return 0;
}

static int enc_buf_prepare(struct vb2_buffer *vb)
{
	struct enc_ctx *c = vb2_get_drv_priv(vb->vb2_queue);
	u32 size = raw_size(c);

	if (V4L2_TYPE_IS_OUTPUT(vb->type)) {
		if (vb2_plane_size(vb, 0) < size || vb->planes[0].data_offset)
			return -EINVAL;
		if (vb2_get_plane_payload(vb, 0) < size)
			vb2_set_plane_payload(vb, 0, size);
	} else if (vb2_plane_size(vb, 0) < c->out_size) {
		return -EINVAL;
	}
	return vc_buf_map(vb);
}

static void enc_buf_queue(struct vb2_buffer *vb)
{
	struct enc_ctx *c = vb2_get_drv_priv(vb->vb2_queue);
	struct vb2_v4l2_buffer *b = to_vb2_v4l2_buffer(vb);

	if (V4L2_TYPE_IS_CAPTURE(vb->type) && vb2_is_streaming(vb->vb2_queue) && v4l2_m2m_dst_buf_is_last(c->fh.m2m_ctx)) {
		vb2_set_plane_payload(vb, 0, 0);
		b->field = V4L2_FIELD_NONE;
		b->sequence = c->seq[1]++;
		v4l2_m2m_last_buffer_done(c->fh.m2m_ctx, b);
		v4l2_event_queue_fh(&c->fh, &eos);
		return;
	}
	v4l2_m2m_buf_queue(c->fh.m2m_ctx, b);
}

static int enc_start(struct vb2_queue *q, unsigned int count)
{
	struct enc_ctx *c = vb2_get_drv_priv(q);

	v4l2_m2m_update_start_streaming_state(c->fh.m2m_ctx, q);
	c->seq[V4L2_TYPE_IS_CAPTURE(q->type)] = 0;
	c->failed = false;
	return 0;
}

static void enc_stop(struct vb2_queue *q)
{
	struct enc_ctx *c = vb2_get_drv_priv(q);
	struct v4l2_m2m_ctx *m = c->fh.m2m_ctx;
	struct vb2_v4l2_buffer *b;

	/* no job runs any more; the next one starts with a new encoder and a key picture */
	encoder_close(c);
	v4l2_m2m_update_stop_streaming_state(m, q);
	while ((b = V4L2_TYPE_IS_OUTPUT(q->type) ? v4l2_m2m_src_buf_remove(m) : v4l2_m2m_dst_buf_remove(m)))
		v4l2_m2m_buf_done(b, VB2_BUF_STATE_ERROR);
	if (V4L2_TYPE_IS_OUTPUT(q->type) && v4l2_m2m_has_stopped(m))
		v4l2_event_queue_fh(&c->fh, &eos);
}

static const struct vb2_ops enc_vb2_ops = {
	.queue_setup = enc_queue_setup,
	.buf_init = vc_buf_init,
	.buf_cleanup = vc_buf_cleanup,
	.buf_out_validate = enc_buf_out_validate,
	.buf_prepare = enc_buf_prepare,
	.buf_queue = enc_buf_queue,
	.start_streaming = enc_start,
	.stop_streaming = enc_stop,
};

/* ---- ioctls ---- */

static int enum_raw(struct file *f, void *p, struct v4l2_fmtdesc *d)
{
	if (d->index >= ARRAY_SIZE(raws))
		return -EINVAL;
	d->pixelformat = raws[d->index].fourcc;
	return 0;
}

static int enum_coded(struct file *f, void *p, struct v4l2_fmtdesc *d)
{
	if (d->index >= ARRAY_SIZE(codeds))
		return -EINVAL;
	d->pixelformat = codeds[d->index].fourcc;
	return 0;
}

static const struct raw *find_raw(u32 fourcc)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(raws); i++)
		if (raws[i].fourcc == fourcc)
			return &raws[i];
	return NULL;
}

static const struct coded *find_coded(u32 fourcc)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(codeds); i++)
		if (codeds[i].fourcc == fourcc)
			return &codeds[i];
	return NULL;
}

static void fit(u32 *w, u32 *h)
{
	*w = clamp(round_up(*w, 2), MIN_SIZE, MAX_SIZE);
	*h = clamp(round_up(*h, 2), MIN_SIZE, MAX_SIZE);
	if (*w * *h > MAX_AREA)
		*h = round_down(MAX_AREA / *w, 2);
}

static void fill(struct enc_ctx *c, struct v4l2_pix_format_mplane *p, bool out)
{
	p->num_planes = 1;
	p->field = V4L2_FIELD_NONE;
	p->flags = 0;
	memset(p->reserved, 0, sizeof(p->reserved));
	memset(p->plane_fmt[0].reserved, 0, sizeof(p->plane_fmt[0].reserved));
	if (out) {
		p->plane_fmt[0].sizeimage = p->plane_fmt[0].bytesperline * p->height * 3 / 2;
	} else {
		p->plane_fmt[0].bytesperline = 0;
		p->plane_fmt[0].sizeimage = clamp(p->plane_fmt[0].sizeimage, OUT_SIZE(p->width, p->height), SZ_32M);
	}
}

static int enc_g_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct enc_ctx *c = to_ctx(file);
	struct v4l2_pix_format_mplane *p = &f->fmt.pix_mp;
	bool out = V4L2_TYPE_IS_OUTPUT(f->type);

	p->width = c->w;
	p->height = c->h;
	p->pixelformat = out ? c->raw->fourcc : c->coded->fourcc;
	p->plane_fmt[0].bytesperline = c->stride;
	p->plane_fmt[0].sizeimage = c->out_size;
	fill(c, p, out);
	p->colorspace = c->colorspace;
	p->xfer_func = c->xfer;
	p->ycbcr_enc = c->ycbcr;
	p->quantization = c->quant;
	return 0;
}

static int enc_try_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct enc_ctx *c = to_ctx(file);
	struct v4l2_pix_format_mplane *p = &f->fmt.pix_mp;

	if (V4L2_TYPE_IS_OUTPUT(f->type)) {
		if (!find_raw(p->pixelformat))
			p->pixelformat = raws[0].fourcc;
		fit(&p->width, &p->height);
		p->plane_fmt[0].bytesperline = ALIGN(clamp(p->plane_fmt[0].bytesperline, p->width, 8192u), 16);
		if (p->pixelformat == V4L2_PIX_FMT_YUV420)	/* the smaller planes have half of it */
			p->plane_fmt[0].bytesperline = ALIGN(p->plane_fmt[0].bytesperline, 32);
	} else {
		if (!find_coded(p->pixelformat))
			p->pixelformat = codeds[0].fourcc;
		p->width = c->w;				/* comes from the pictures */
		p->height = c->h;
		p->colorspace = c->colorspace;
		p->xfer_func = c->xfer;
		p->ycbcr_enc = c->ycbcr;
		p->quantization = c->quant;
	}
	fill(c, p, V4L2_TYPE_IS_OUTPUT(f->type));
	return 0;
}

static int enc_s_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct enc_ctx *c = to_ctx(file);
	struct v4l2_pix_format_mplane *p = &f->fmt.pix_mp;
	bool out = V4L2_TYPE_IS_OUTPUT(f->type);

	if (vb2_is_busy(v4l2_m2m_get_vq(c->fh.m2m_ctx, f->type)))
		return -EBUSY;
	enc_try_fmt(file, priv, f);
	if (!out) {
		c->coded = find_coded(p->pixelformat);
		c->out_size = p->plane_fmt[0].sizeimage;
		return 0;
	}
	c->raw = find_raw(p->pixelformat);
	c->w = c->crop_w = p->width;
	c->h = c->crop_h = p->height;
	c->stride = p->plane_fmt[0].bytesperline;
	c->colorspace = p->colorspace;
	c->xfer = p->xfer_func;
	c->ycbcr = p->ycbcr_enc;
	c->quant = p->quantization;
	if (!vb2_is_busy(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx)))
		c->out_size = max(c->out_size, OUT_SIZE(c->w, c->h));	/* never less than told before */
	return 0;
}

static int enc_g_selection(struct file *file, void *priv, struct v4l2_selection *s)
{
	struct enc_ctx *c = to_ctx(file);

	if (s->type != V4L2_BUF_TYPE_VIDEO_OUTPUT)
		return -EINVAL;
	s->r = (struct v4l2_rect){ 0, 0, c->w, c->h };
	if (s->target == V4L2_SEL_TGT_CROP)
		s->r = (struct v4l2_rect){ 0, 0, c->crop_w, c->crop_h };
	else if (s->target != V4L2_SEL_TGT_CROP_DEFAULT && s->target != V4L2_SEL_TGT_CROP_BOUNDS)
		return -EINVAL;
	return 0;
}

static int enc_s_selection(struct file *file, void *priv, struct v4l2_selection *s)
{
	struct enc_ctx *c = to_ctx(file);

	if (s->type != V4L2_BUF_TYPE_VIDEO_OUTPUT || s->target != V4L2_SEL_TGT_CROP)
		return -EINVAL;
	if (vb2_is_streaming(v4l2_m2m_get_src_vq(c->fh.m2m_ctx)))
		return -EBUSY;
	s->r.left = s->r.top = 0;
	s->r.width = clamp(round_up(s->r.width, 2), MIN_SIZE, c->w);
	s->r.height = clamp(round_up(s->r.height, 2), MIN_SIZE, c->h);
	c->crop_w = s->r.width;
	c->crop_h = s->r.height;
	return 0;
}

static int enc_g_parm(struct file *file, void *priv, struct v4l2_streamparm *a)
{
	struct enc_ctx *c = to_ctx(file);

	if (!V4L2_TYPE_IS_OUTPUT(a->type))
		return -EINVAL;
	a->parm.output.capability = V4L2_CAP_TIMEPERFRAME;
	a->parm.output.timeperframe = c->tpf;
	return 0;
}

static int enc_s_parm(struct file *file, void *priv, struct v4l2_streamparm *a)
{
	struct enc_ctx *c = to_ctx(file);
	struct v4l2_fract *t = &a->parm.output.timeperframe;

	if (!V4L2_TYPE_IS_OUTPUT(a->type))
		return -EINVAL;
	if (!t->numerator || !t->denominator)
		*t = (struct v4l2_fract){ 1, 30 };
	c->tpf = *t;
	atomic_set(&c->new_fps, 1);
	return enc_g_parm(file, priv, a);
}

static int enc_framesizes(struct file *file, void *priv, struct v4l2_frmsizeenum *s)
{
	if (s->index || (!find_raw(s->pixel_format) && !find_coded(s->pixel_format)))
		return -EINVAL;
	s->type = V4L2_FRMSIZE_TYPE_STEPWISE;
	s->stepwise = (struct v4l2_frmsize_stepwise){ MIN_SIZE, MAX_SIZE, 2, MIN_SIZE, MAX_SIZE, 2 };
	return 0;
}

static int enc_frameintervals(struct file *file, void *priv, struct v4l2_frmivalenum *i)
{
	if (i->index || (!find_raw(i->pixel_format) && !find_coded(i->pixel_format)) || i->width < MIN_SIZE || i->height < MIN_SIZE ||
	    i->width > MAX_SIZE || i->height > MAX_SIZE)
		return -EINVAL;
	i->type = V4L2_FRMIVAL_TYPE_CONTINUOUS;
	i->stepwise.min = (struct v4l2_fract){ 1, 240 };
	i->stepwise.max = (struct v4l2_fract){ 1, 1 };
	i->stepwise.step = (struct v4l2_fract){ 1, 1 };
	return 0;
}

static int enc_cmd(struct file *file, void *priv, struct v4l2_encoder_cmd *ec)
{
	struct enc_ctx *c = to_ctx(file);
	struct v4l2_m2m_ctx *m = c->fh.m2m_ctx;
	int ret = v4l2_m2m_ioctl_try_encoder_cmd(file, priv, ec);

	if (ret)
		return ret;
	if (!vb2_is_streaming(v4l2_m2m_get_src_vq(m)) || !vb2_is_streaming(v4l2_m2m_get_dst_vq(m)))
		return 0;
	ret = v4l2_m2m_ioctl_encoder_cmd(file, priv, ec);
	if (ret)
		return ret;
	if (ec->cmd == V4L2_ENC_CMD_STOP && v4l2_m2m_has_stopped(m))
		v4l2_event_queue_fh(&c->fh, &eos);
	if (ec->cmd == V4L2_ENC_CMD_START) {
		vb2_clear_last_buffer_dequeued(v4l2_m2m_get_dst_vq(m));
		atomic_set(&c->key_now, 1);
		v4l2_m2m_try_schedule(m);
	}
	return 0;
}

static int subscribe(struct v4l2_fh *fh, const struct v4l2_event_subscription *sub)
{
	if (sub->type == V4L2_EVENT_EOS)
		return v4l2_event_subscribe(fh, sub, 0, NULL);
	return v4l2_ctrl_subscribe_event(fh, sub);
}

static const struct v4l2_ioctl_ops enc_ioctl_ops = {
	.vidioc_querycap = vc_querycap,
	.vidioc_enum_fmt_vid_out = enum_raw,
	.vidioc_enum_fmt_vid_cap = enum_coded,
	.vidioc_g_fmt_vid_out_mplane = enc_g_fmt,
	.vidioc_g_fmt_vid_cap_mplane = enc_g_fmt,
	.vidioc_try_fmt_vid_out_mplane = enc_try_fmt,
	.vidioc_try_fmt_vid_cap_mplane = enc_try_fmt,
	.vidioc_s_fmt_vid_out_mplane = enc_s_fmt,
	.vidioc_s_fmt_vid_cap_mplane = enc_s_fmt,
	.vidioc_g_selection = enc_g_selection,
	.vidioc_s_selection = enc_s_selection,
	.vidioc_g_parm = enc_g_parm,
	.vidioc_s_parm = enc_s_parm,
	.vidioc_enum_framesizes = enc_framesizes,
	.vidioc_enum_frameintervals = enc_frameintervals,
	.vidioc_reqbufs = v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf = v4l2_m2m_ioctl_querybuf,
	.vidioc_qbuf = v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf = v4l2_m2m_ioctl_dqbuf,
	.vidioc_prepare_buf = v4l2_m2m_ioctl_prepare_buf,
	.vidioc_create_bufs = v4l2_m2m_ioctl_create_bufs,
	.vidioc_remove_bufs = v4l2_m2m_ioctl_remove_bufs,
	.vidioc_expbuf = v4l2_m2m_ioctl_expbuf,
	.vidioc_streamon = v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff = v4l2_m2m_ioctl_streamoff,
	.vidioc_try_encoder_cmd = v4l2_m2m_ioctl_try_encoder_cmd,
	.vidioc_encoder_cmd = enc_cmd,
	.vidioc_subscribe_event = subscribe,
	.vidioc_unsubscribe_event = v4l2_event_unsubscribe,
};

static int enc_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct enc_ctx *c = container_of(ctrl->handler, struct enc_ctx, ctrls);

	if (ctrl->id == V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME)
		atomic_set(&c->key_now, 1);
	else if (ctrl->id == V4L2_CID_MPEG_VIDEO_BITRATE)
		atomic_set(&c->new_rate, 1);
	return 0;				/* the rest counts from the next start on */
}

static const struct v4l2_ctrl_ops enc_ctrl_ops = { .s_ctrl = enc_s_ctrl };

static int enc_controls(struct enc_ctx *c)
{
	struct v4l2_ctrl_handler *h = &c->ctrls;
	const struct v4l2_ctrl_ops *o = &enc_ctrl_ops;

	v4l2_ctrl_handler_init(h, 14);
	c->c_rate = v4l2_ctrl_new_std(h, o, V4L2_CID_MPEG_VIDEO_BITRATE, 64000, 200000000, 1, 4000000);
	c->c_mode = v4l2_ctrl_new_std_menu(h, o, V4L2_CID_MPEG_VIDEO_BITRATE_MODE, V4L2_MPEG_VIDEO_BITRATE_MODE_CBR, 0,
					   V4L2_MPEG_VIDEO_BITRATE_MODE_VBR);
	c->c_gop = v4l2_ctrl_new_std(h, o, V4L2_CID_MPEG_VIDEO_GOP_SIZE, 1, 1000, 1, 60);
	v4l2_ctrl_new_std(h, o, V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 0, 0, 0, 0);
	v4l2_ctrl_new_std(h, o, V4L2_CID_MPEG_VIDEO_B_FRAMES, 0, 0, 1, 0);
	c->c_repeat = v4l2_ctrl_new_std(h, o, V4L2_CID_MPEG_VIDEO_REPEAT_SEQ_HEADER, 0, 1, 1, 1);
	v4l2_ctrl_new_std_menu(h, o, V4L2_CID_MPEG_VIDEO_HEADER_MODE, V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME,
			       BIT(V4L2_MPEG_VIDEO_HEADER_MODE_SEPARATE), V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME);
	c->c_profile = v4l2_ctrl_new_std_menu(h, o, V4L2_CID_MPEG_VIDEO_H264_PROFILE, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH,
					      BIT(V4L2_MPEG_VIDEO_H264_PROFILE_EXTENDED), V4L2_MPEG_VIDEO_H264_PROFILE_HIGH);
	c->c_level = v4l2_ctrl_new_std_menu(h, o, V4L2_CID_MPEG_VIDEO_H264_LEVEL, V4L2_MPEG_VIDEO_H264_LEVEL_5_2, 0,
					    V4L2_MPEG_VIDEO_H264_LEVEL_3_0);
	c->c_hprofile = v4l2_ctrl_new_std_menu(h, o, V4L2_CID_MPEG_VIDEO_HEVC_PROFILE, V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN, 0,
					       V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN);
	c->c_hlevel = v4l2_ctrl_new_std_menu(h, o, V4L2_CID_MPEG_VIDEO_HEVC_LEVEL, V4L2_MPEG_VIDEO_HEVC_LEVEL_6_2, 0,
					     V4L2_MPEG_VIDEO_HEVC_LEVEL_1);
	v4l2_ctrl_new_std(h, o, V4L2_CID_MIN_BUFFERS_FOR_OUTPUT, 1, 1, 1, 1);
	if (h->error)
		return h->error;
	return v4l2_ctrl_handler_setup(h);
}

static int enc_queue_init(void *priv, struct vb2_queue *src, struct vb2_queue *dst)
{
	struct enc_ctx *c = priv;

	return vc_queue_init(src, c, &enc_vb2_ops, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, &c->lock) ?:
	       vc_queue_init(dst, c, &enc_vb2_ops, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, &c->lock);
}

static int enc_open(struct file *file)
{
	struct enc_ctx *c = kzalloc(sizeof(*c), GFP_KERNEL);
	int ret;

	if (!c)
		return -ENOMEM;
	v4l2_fh_init(&c->fh, vc.vfd[0]);
	mutex_init(&c->lock);
	mutex_init(&c->ring_lock);
	init_waitqueue_head(&c->wq);
	INIT_WORK(&c->work, enc_work);
	c->raw = &raws[0];
	c->coded = &codeds[0];
	c->w = c->crop_w = c->stride = 1280;
	c->h = c->crop_h = 720;
	c->out_size = OUT_SIZE(c->w, c->h);
	c->colorspace = V4L2_COLORSPACE_REC709;
	c->tpf = (struct v4l2_fract){ 1, 30 };
	ret = enc_controls(c);
	if (ret)
		goto fail;
	c->fh.ctrl_handler = &c->ctrls;
	c->fh.m2m_ctx = v4l2_m2m_ctx_init(vc.m2m[0], c, enc_queue_init);
	if (IS_ERR(c->fh.m2m_ctx)) {
		ret = PTR_ERR(c->fh.m2m_ctx);
		goto fail;
	}
	v4l2_fh_add(&c->fh, file);
	return 0;
fail:
	v4l2_ctrl_handler_free(&c->ctrls);
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return ret;
}

static int enc_release(struct file *file)
{
	struct enc_ctx *c = to_ctx(file);

	v4l2_m2m_ctx_release(c->fh.m2m_ctx);
	encoder_close(c);
	v4l2_ctrl_handler_free(&c->ctrls);
	v4l2_fh_del(&c->fh, file);
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return 0;
}

static const struct v4l2_file_operations enc_fops = {
	.owner = THIS_MODULE,
	.open = enc_open,
	.release = enc_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

int vc_enc_register(void)
{
	struct video_device *v = video_device_alloc();
	int ret;

	if (!v)
		return -ENOMEM;
	vc.m2m[0] = v4l2_m2m_init(&enc_m2m_ops);
	if (IS_ERR(vc.m2m[0])) {
		ret = PTR_ERR(vc.m2m[0]);
		vc.m2m[0] = NULL;
		video_device_release(v);
		return ret;
	}
	strscpy(v->name, "MT6993 video encoder", sizeof(v->name));
	v->fops = &enc_fops;
	v->ioctl_ops = &enc_ioctl_ops;
	v->release = video_device_release;
	v->lock = &vc.lock;
	v->v4l2_dev = &vc.v4l2;
	v->vfl_dir = VFL_DIR_M2M;
	v->device_caps = V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING;
	vc.vfd[0] = v;
	ret = video_register_device(v, VFL_TYPE_VIDEO, -1);
	if (ret) {
		video_device_release(v);
		vc.vfd[0] = NULL;
		v4l2_m2m_release(vc.m2m[0]);
		vc.m2m[0] = NULL;
		return ret;
	}
	v4l2_info(&vc.v4l2, "encoder: /dev/video%d\n", v->num);
	return 0;
}
