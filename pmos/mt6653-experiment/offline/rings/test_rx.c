// Model AP queue allocation order, with copy-backed event buffers.
static void *event(struct GL_HIF_INFO *h, struct RTMP_DMABUF *b, unsigned n, unsigned i)
{
    assert(i < 128 && (n == RX_RING_EVT || n == RX_RING_TXDONE0));
    b->fgIsCopyPath = true;
    b->AllocVa = event_pool[n][i];
    b->AllocPa = (uintptr_t)b->AllocVa;
    return b->AllocVa;
}
static void unmap(struct GL_HIF_INFO *h, dma_addr_t addr, size_t size)
{
    struct sk_buff *p = (void *)(uintptr_t)addr;
    assert(size == 2352 && p && p->mapped);
    p->mapped = false;
    mappings--;
}
static void release(struct GL_HIF_INFO *h, void *p, unsigned n)
{
    dev_kfree_skb(p);
}
static const unsigned queues[] = {0, 1, 2, 5, 3};
static const unsigned hw[] = {4, 7, 5, 8, 0, 6};
static bool halWpdmaAllocRing(struct GLUE_INFO *g, bool allocate)
{
    for (unsigned i = 0; i < ARRAY_SIZE(queues); ++i) {
        unsigned q = queues[i];
        if (!halWpdmaAllocRxRing(g, q, 128, 16, halIsDataRing(0, q) ? 2352 : 3840, allocate))
            return false;
    }
    return true;
}
static void trial(int ring, int desc, int skb, int map)
{
    static struct GLUE_INFO g;
    struct ADAPTER ad = { .prGlueInfo = &g };
    struct GL_HIF_INFO *h = &g.rHifInfo;
    memset(&g, 0, sizeof(g));
    g.prAdapter = &ad;
    h->prGlueInfo = &g;
    h->rMemOps = (struct HIF_MEM_OPS){halZeroCopyPathAllocDesc, halZeroCopyPathAllocRxBuf,
                                      event, unmap, release};
    vivo_rx_ring = ring;
    fail_desc = desc;
    fail_skb = skb;
    fail_map = map;
    attempts = 0;
    bool ok = init(&ad);
    assert(ok == (desc < 0 && !skb && !map));
    if (ok) {
        assert(descs == 5 && mappings == (ring ? 3328 : 384) && packets == mappings);
        assert(halWpdmaAllocRing(&g, false));
        for (unsigned j = 0; j < ARRAY_SIZE(queues); ++j) {
            unsigned q = queues[j], n = ring == hw[q] ? 3072 : 128;
            assert(h->RxRing[q].u4RingSize == n && h->RxDescRing[q].AllocSize == n * 16);
            for (unsigned i = 0; i < n; ++i) {
                struct RTMP_DMACB *c = &h->RxRing[q].Cell[i];
                struct RXD_STRUCT *d = c->AllocVa;
                assert(d->SDPtr0 == (uint32_t)c->DmaBuf.AllocPa && d->SDLen0 == c->DmaBuf.AllocSize);
                assert(c->pPacket && !d->DMADONE);
            }
        }
        halWpdmaFreeRing(&g);
    }
    assert(!descs && !packets && !mappings);
}
int main(void)
{
    const int rings[] = {0, 4, 5, 6};
    unsigned tests = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(rings); i++) {
        int r = rings[i];
        trial(r, -1, 0, 0);
        tests++;
        for (unsigned j = 0; j < ARRAY_SIZE(queues); ++j) {
            trial(r, queues[j], 0, 0);
            tests++;
        }
        int offset = 0;
        for (unsigned hw_idx = 4; hw_idx <= 6; ++hw_idx) {
            int n = r == hw_idx ? 3072 : 128;
            const int pos[] = {1, n / 2, n};
            for (unsigned j = 0; j < ARRAY_SIZE(pos); j++) {
                trial(r, -1, offset + pos[j], 0);
                trial(r, -1, 0, offset + pos[j]);
                tests += 2;
            }
            offset += n;
        }
    }
    printf("%u host RX allocation cases passed\n", tests);
}
