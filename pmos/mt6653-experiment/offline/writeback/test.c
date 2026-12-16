// SPDX-License-Identifier: GPL-2.0
/* Compile with test.py. There are no device accesses in this harness. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include "wf_wfdma_host_dma0.h"

typedef uint32_t u32;
typedef uint64_t dma_addr_t;
#define PAGE_SIZE 4096
#define TRUE true
#define IS_ALIGNED(x, n) (!((x) % (n)))
#define DMA_BIT_MASK(n) ((1ULL << (n)) - 1)
#define BUILD_BUG_ON(x) _Static_assert(!(x), #x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define READ_ONCE(x) (x)
#define dma_rmb() ((void)0)
#define IS_FEATURE_ENABLED(x) (x)
#define INC_RING_INDEX(x, n) ((x) = ((x) + 1) % (n))
#define halIsWfdmaRxReady(ring, index) (assert(0), false)
#define HAL_RMCR_RD(reason, adapter, reg, value) assert(0)
#define NUM_OF_RX_RING 6
#define GFP_KERNEL 0
#define CFG_ENABLE_MAWD_MD_RING 0

enum { TX_RING_DATA0, TX_RING_DATA1, TX_RING_DATA2, TX_RING_DATA3,
       TX_RING_DATA_PRIO, TX_RING_DATA_ALTX, TX_RING_CMD, TX_RING_FWDL };
enum { RX_RING_DATA0, RX_RING_EVT, RX_RING_DATA1, RX_RING_DATA2, RX_RING_TXDONE0 };
struct RTMP_TX_RING { uint16_t *pu2EmiDidx; bool fgEnEmiDidx; };
struct RTMP_RX_RING {
	uint16_t *pu2EmiDidx;
	bool fgEnEmiDidx;
	u32 u4RingSize, RxCpuIdx, RxDmaIdx, hw_didx_mask, hw_didx_shift;
};
struct RTMP_DMABUF { void *AllocVa; dma_addr_t AllocPa; size_t AllocSize; };
struct device { dma_addr_t coherent_dma_mask; };
struct pci_dev { struct device dev; bool msi_enabled; };
struct BUS_INFO {
	struct { bool fgMsiEnabled; unsigned u4MsiNum; } pcie_msi_info;
	unsigned u4DmaMask;
};
struct mt66xx_chip_info { struct BUS_INFO *bus_info; bool is_support_wfdma_write_back; };
struct WIFI_VAR { bool fgEnWfdmaNoMmioRead; };
struct ADAPTER { struct mt66xx_chip_info *chip_info; struct WIFI_VAR rWifiVar; };
struct GL_HIF_INFO {
	struct pci_dev *pdev, *prDmaDev;
	struct RTMP_DMABUF rRingDmyRd, rRingIntSta, rRingDidx, rRingMdDidx;
	u32 u4WbIntSta;
	struct RTMP_RX_RING RxRing[NUM_OF_RX_RING];
};
struct GLUE_INFO { struct GL_HIF_INFO rHifInfo; struct ADAPTER *prAdapter; };

static unsigned int mt6653_emi;
static struct pci_dev pci = { { UINT32_MAX }, true };
static struct BUS_INFO bus = { { true, 32 }, 32 };
static struct mt66xx_chip_info chip = { &bus, true };
static struct ADAPTER adapter = { .chip_info = &chip };
static unsigned char page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static dma_addr_t dma;
static unsigned allocations, writes, barriers;
static bool fail;

static void *dmam_alloc_coherent(struct device *dev, size_t size, dma_addr_t *out, int flags)
{
	assert(dev == &pci.dev && size == PAGE_SIZE && flags == GFP_KERNEL);
	allocations++;
	*out = dma;
	return fail ? NULL : page;
}

static void dma_wmb(void) { barriers++; }

static void log_write(struct ADAPTER *ad, u32 addr, u32 value)
{
	/* Expected pre-download AP sequence, relative to the host DMA0 base. */
	const u32 offsets[] = { 0x204, 0x188, 0x18c, 0x160, 0x164, 0x168, 0x150, 0x158 };
	const u32 values[] = { 0, dma, 0, dma + 0x400, dma + 0x300,
			       0x80000100, UINT32_MAX, 0xf800 };
	assert(ad == &adapter && writes < 8 && barriers == (writes > 0));
	assert(addr == WF_WFDMA_HOST_DMA0_BASE + offsets[writes]);
	assert(value == values[writes]);
	writes++;
}
#define HAL_MCR_WR log_write
#include "driver.inc"

static struct GLUE_INFO fresh(void)
{
	return (struct GLUE_INFO) {
		.rHifInfo = { .pdev = &pci, .prDmaDev = &pci },
		.prAdapter = &adapter,
	};
}

static void reject(dma_addr_t address)
{
	struct GLUE_INFO glue = fresh();

	dma = address;
	assert(!pd2502_wb_init(&glue, true));
	assert(!glue.rHifInfo.rRingDidx.AllocVa);
	assert(!glue.rHifInfo.rRingIntSta.AllocVa);
	assert(!glue.rHifInfo.rRingDmyRd.AllocVa);
	assert(!pd2502_wb_init(&glue, false));
}

static void accept(dma_addr_t address)
{
	struct GLUE_INFO glue = fresh();
	struct GL_HIF_INFO *hif = &glue.rHifInfo;
	struct RTMP_TX_RING cmd = {0}, fwdl = {0};
	struct RTMP_RX_RING evt = {0};

	dma = address;
	allocations = writes = barriers = 0;
	memset(page, 0xa5, PAGE_SIZE);
	assert(pd2502_wb_init(&glue, true));
	assert(!pd2502_wb_init(&glue, true));
	assert(hif->rRingDmyRd.AllocVa == page && hif->rRingDmyRd.AllocSize == 4);
	assert(hif->rRingIntSta.AllocVa == page + 0x300 && hif->rRingIntSta.AllocSize == 4);
	assert(hif->rRingDidx.AllocVa == page + 0x400 && hif->rRingDidx.AllocSize == 32);
	mt6653WfdmaTxRingWbExtCtrl(&glue, &cmd, TX_RING_CMD);
	mt6653WfdmaTxRingWbExtCtrl(&glue, &fwdl, TX_RING_FWDL);
	mt6653WfdmaRxRingWbExtCtrl(&glue, &evt, RX_RING_EVT);
	assert(cmd.fgEnEmiDidx && fwdl.fgEnEmiDidx && evt.fgEnEmiDidx);
	assert((void *)cmd.pu2EmiDidx == page + 0x40e);
	assert((void *)fwdl.pu2EmiDidx == page + 0x410);
	assert((void *)evt.pu2EmiDidx == page + 0x41c);
	/* CPU index 3 means descriptor 4 is next. A status bit alone
	 * cannot supply a packet and a new DIDX needs no IRQ to be polled.
	 */
	evt.RxCpuIdx = 3;
	evt.u4RingSize = 128;
	evt.hw_didx_mask = 0xfff;
	hif->RxRing[RX_RING_EVT] = evt;
	*(u32 *)hif->rRingIntSta.AllocVa = 1U << 14;
	*evt.pu2EmiDidx = 4;
	assert(halWpdmaGetRxDmaDoneCnt(&glue, RX_RING_EVT) == 0);
	*(u32 *)hif->rRingIntSta.AllocVa = 0;
	*evt.pu2EmiDidx = 5;
	assert(halWpdmaGetRxDmaDoneCnt(&glue, RX_RING_EVT) == 1);
	memset(page, 0, PAGE_SIZE);
	mt6653ConfigEmiIntMask(&glue, true);
	assert(writes == 8 && barriers == 1);
	memset(page, 0x5a, PAGE_SIZE);
	hif->u4WbIntSta = 0xffff;
	assert(pd2502_wb_init(&glue, false));
	assert(allocations == 1 && !hif->u4WbIntSta);
	for (size_t i = 0; i < sizeof(page); i++)
		assert(!page[i]);
}

int main(void)
{
	for (mt6653_emi = 0xe9000000; mt6653_emi <= 0xea000000; mt6653_emi += 0x1000000) {
		dma_addr_t first = mt6653_emi + 0x1700000;
		dma_addr_t last = first + 0x1900000 - PAGE_SIZE;

		accept(first);
		accept(last);
		reject(first - PAGE_SIZE);
		reject(first + 1);
		reject(last + 256);
		reject(first + (1ULL << 32));
		fail = true;
		reject(first);
		fail = false;
		pci.dev.coherent_dma_mask = DMA_BIT_MASK(36);
		reject(first);
		pci.dev.coherent_dma_mask = UINT32_MAX;
		bus.pcie_msi_info.u4MsiNum = 1;
		reject(first);
		bus.pcie_msi_info.u4MsiNum = 32;
		pci.msi_enabled = false;
		reject(first);
		pci.msi_enabled = true;
	}
	mt6653_emi = 0xe8000000;
	reject(mt6653_emi + 0x1700000);
	puts("PASS for both DMA pools, allocation failures, address and MSI guards, reset reuse, TX15/TX16/RX7 offsets, event polling and eight AP writes");
}
