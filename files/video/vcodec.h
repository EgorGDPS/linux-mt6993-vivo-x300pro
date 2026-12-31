/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MT6993_VCODEC_H
#define MT6993_VCODEC_H
#include <linux/completion.h>
#include <linux/dma-mapping.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/videodev2.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-dma-sg.h>
#include "vcp.h"

struct vc_prefix { u32 msg, ctx; u64 name; s32 status; u32 pad; };	/* VCP -> us and our answers */

/* one encoder or decoder inside of VCP */
struct vc_inst {
	u64 name;			/* ours */
	u64 vcu;			/* VCP's */
	u32 codec;			/* number in the firmware's table */
	bool enc, dead;
	u8 *vsi;			/* its shared settings */
	struct mutex lock;		/* one command at a time */
	struct completion done;
	u32 want, reply[VCP_MSG_MAX / 4];
	struct list_head mem;
	void (*event)(void *priv);	/* finished buffers may be there; from the message thread */
	void *priv;
};

struct vc_dev {
	struct platform_device *pdev;
	struct v4l2_device v4l2;
	struct video_device *vfd[2];	/* encoder, decoder */
	struct v4l2_m2m_dev *m2m[2];
	struct mutex lock;
	struct workqueue_struct *wq[2], *copy_wq;
};

extern struct vc_dev vc;
extern int debug, dvfs;
#define dbg(level, fmt, ...) do { if (debug >= (level)) pr_info("mt6993-vcodec: " fmt, ##__VA_ARGS__); } while (0)

struct vc_inst *vc_open(bool enc, u32 codec, void (*event)(void *), void *priv);
void vc_close(struct vc_inst *in);
int vc_cmd(struct vc_inst *in, u32 to, u32 cmd, const void *body, int len);	/* body: what follows after the first 16 bytes */
int vc_param(struct vc_inst *in, u32 id, int n, u32 a, u32 b);
int vc_query(u32 id, void *to, int len);

static inline u32 get32(struct vc_inst *in, int at) { return READ_ONCE(*(u32 *)(in->vsi + at)); }
static inline u64 get64(struct vc_inst *in, int at) { return READ_ONCE(*(u64 *)(in->vsi + at)); }
static inline void set32(struct vc_inst *in, int at, u32 v) { WRITE_ONCE(*(u32 *)(in->vsi + at), v); }
static inline void set64(struct vc_inst *in, int at, u64 v) { WRITE_ONCE(*(u64 *)(in->vsi + at), v); }

/* a buffer of either queue, with its place in VCP's memory */
struct vc_buf {
	struct v4l2_m2m_buffer m2m;
	struct vcp_map *map;
	u64 iova;
	u32 sum;			/* of the pages behind it: an imported buffer can move */
	bool in_vcp;
	bool early;			/* decoder: used up before the worker knew that it was accepted */
};
static inline struct vc_buf *to_vc(struct vb2_buffer *vb)
{
	return container_of(to_vb2_v4l2_buffer(vb), struct vc_buf, m2m.vb);
}

int vc_buf_init(struct vb2_buffer *vb);
void vc_buf_cleanup(struct vb2_buffer *vb);
int vc_buf_map(struct vb2_buffer *vb);
int vc_queue_init(struct vb2_queue *q, void *priv, const struct vb2_ops *ops, u32 type, struct mutex *lock);
int vc_querycap(struct file *file, void *priv, struct v4l2_capability *cap);

int vc_enc_register(void);
int vc_dec_register(void);
#endif
