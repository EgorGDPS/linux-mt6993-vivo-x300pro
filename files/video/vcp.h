/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6993 video helper processor (VCP): what mt6993-vcp.ko offers to mt6993-vcodec.ko */
#ifndef MT6993_VCP_H
#define MT6993_VCP_H
#include <linux/scatterlist.h>
#include <linux/types.h>

#define VCP_VDEC	1		/* receivers of messages */
#define VCP_VDEC_BUFS	2
#define VCP_VENC	3
#define VCP_MSG_MAX	64

/* 4 MB of uncached memory seen by both sides; VCP was told of it at its start (laid out as in Android) */
#define SHM_MMDVFS	0x000000	/* a page each, as in the phone's vcp-mem-tbl */
#define SHM_MMQOS	0x001000
#define SHM_VDEC	0x003000
#define SHM_VDEC_LEN	0x078000
#define SHM_VENC	0x07b000
#define SHM_VENC_LEN	0x012000
#define SHM_HDR		0x220000	/* 64 places of 4 KB for the encoders' headers */
#define SHM_STRINGS	0x210000	/* ours: empty property and log strings, a page each (encoder 2, decoder 2) */
#define SHM_SIZE	0x400000

struct vcp_map;			/* memory that VCP and the codec see */

/* rx is called from one thread, may sleep, must not wait for another message */
int vcp_register(void (*rx)(void *priv, u32 from, void *msg, u32 len), void *priv);
void vcp_unregister(void);
int vcp_send(u32 to, const void *msg, u32 len);
void vcp_busy(bool busy);		/* somebody waits for an answer: poll quickly while there is no interrupt */
void vcp_dump(const char *why);
void *vcp_shm(u32 offset);
u64 vcp_shm_iova(void);

struct vcp_map *vcp_map_sgt(struct sg_table *sgt, u64 *iova);	/* pages already mapped for DMA */
struct vcp_map *vcp_alloc(size_t len, u64 *iova);		/* zeroed pages without a kernel address */
const void *vcp_vmap(struct vcp_map *m);			/* for reading by the CPU; memory of vcp_alloc only */
void vcp_sync_cpu(struct vcp_map *m);				/* before each reading of what the codec wrote */
void vcp_map_get(struct vcp_map *m);
void vcp_map_put(struct vcp_map *m);
#endif
