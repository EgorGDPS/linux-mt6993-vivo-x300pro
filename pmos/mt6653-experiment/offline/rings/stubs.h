// Host-only subset of the PD2502 cold allocation path. All addresses are synthetic.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NUM_OF_RX_RING 6
enum { RX_RING_DATA0 = 0, RX_RING_EVT, RX_RING_DATA1, RX_RING_TXDONE0,
       RX_RING_TXDONE1, RX_RING_DATA2 };
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ASSERT assert
#define FALSE false
#define DBGLOG(...)
#define log_dbg(...)
#define pr_info(...)
#define DMA_LOWER_32BITS_MASK UINT32_MAX
#define KAL_DMA_FROM_DEVICE 1

typedef uint64_t phys_addr_t, dma_addr_t;
struct sk_buff { uint8_t bytes[2352]; bool mapped; };
struct RXD_STRUCT { uint32_t SDPtr0, SDPtr1, SDLen0; uint16_t DMADONE, MagicCnt; };
struct RTMP_DMABUF { void *AllocVa; phys_addr_t AllocPa; size_t AllocSize; bool fgIsCopyPath; };
struct RTMP_DMACB {
    void *AllocVa, *pPacket, *prToken;
    phys_addr_t AllocPa;
    size_t AllocSize;
    struct RTMP_DMABUF DmaBuf;
};
struct RTMP_RX_RING {
    struct RTMP_DMACB Cell[4095];
    uint32_t u4BufSize, u4RingSize, u4RingIdx, u4MagicCnt;
    bool fgRxSegPkt;
};
struct GL_HIF_INFO;
struct HIF_MEM_OPS {
    void (*allocRxDesc)(struct GL_HIF_INFO *, struct RTMP_DMABUF *, uint32_t);
    void *(*allocRxDataBuf)(struct GL_HIF_INFO *, struct RTMP_DMABUF *, uint32_t, uint32_t);
    void *(*allocRxEvtBuf)(struct GL_HIF_INFO *, struct RTMP_DMABUF *, uint32_t, uint32_t);
    void (*unmapRxBuf)(struct GL_HIF_INFO *, dma_addr_t, size_t);
    void (*freePacket)(struct GL_HIF_INFO *, void *, uint32_t);
};
struct GL_HIF_INFO {
    struct HIF_MEM_OPS rMemOps;
    struct GLUE_INFO *prGlueInfo;
    struct RTMP_RX_RING RxRing[NUM_OF_RX_RING];
    struct RTMP_DMABUF RxDescRing[NUM_OF_RX_RING];
};
struct WIFI_VAR { int dummy; };
struct ADAPTER { struct GLUE_INFO *prGlueInfo; struct mt66xx_chip_info *chip_info; struct WIFI_VAR rWifiVar; };
struct GLUE_INFO { struct ADAPTER *prAdapter; struct GL_HIF_INFO rHifInfo; };

unsigned int vivo_rx_ring;
static int fail_desc, fail_skb, fail_map, descs, packets, mappings, attempts;
static uint8_t event_pool[NUM_OF_RX_RING][128][3840];
static bool halWpdmaAllocRing(struct GLUE_INFO *, bool);
#define RX_RING 0
static bool halIsDataRing(int type, unsigned int n)
{
    return n == RX_RING_DATA0 || n == RX_RING_DATA1 || n == RX_RING_DATA2;
}
static void halZeroCopyPathAllocDesc(struct GL_HIF_INFO *h, struct RTMP_DMABUF *b, unsigned int n)
{
    if (n == fail_desc)
        return;
    b->AllocVa = calloc(1, b->AllocSize);
    assert(b->AllocVa);
    b->AllocPa = (uintptr_t)b->AllocVa;
    descs++;
}
static void halWpdmaFreeRingDesc(struct GLUE_INFO *g, struct RTMP_DMABUF *b)
{
    if (b->AllocVa) {
        free(b->AllocVa);
        b->AllocVa = NULL;
        descs--;
    }
}
static struct sk_buff *__nicRxPacketAlloc(struct GLUE_INFO *g, uint8_t **va, int id)
{
    if (++attempts == fail_skb)
        return NULL;
    struct sk_buff *skb = calloc(1, sizeof(*skb));
    assert(skb);
    *va = skb->bytes;
    packets++;
    return skb;
}
static void dev_kfree_skb(struct sk_buff *skb)
{
    assert(!skb->mapped);
    free(skb);
    packets--;
}
static bool halDmaMapSingleRetry(struct GL_HIF_INFO *h, void *va, size_t size, int dir, dma_addr_t *addr)
{
    assert(size == 2352);
    if (attempts == fail_map) {
        *addr = UINT64_MAX;
        return false;
    }
    ((struct sk_buff *)va)->mapped = true;
    *addr = (uintptr_t)va;
    mappings++;
    return true;
}
