// SPDX-License-Identifier: GPL-2.0
/*
 * Early ramoops console for MT6993 bringup.
 * Phase 1 (earlycon): runs inside parse_early_param() at 0.000000s using
 *   early_memremap(0xaec0f000, 256 KiB) + dc cvac cache clean.
 * Phase 2 (console_initcall): switches to ioremap_wc(0xaec0f000, 2 MiB)
 *   before early_ioremap window is torn down.
 */

#include <linux/console.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/serial_core.h>
#include <linux/string.h>
#include <asm/barrier.h>
#include <asm/early_ioremap.h>

#define EARLY_RAMOOPS_ADDR	0xaec0f000UL
#define EARLY_RAMOOPS_EARLY_SZ	0x00010000UL /* 64 KiB (safe within NR_FIX_BTMAPS) */
#define EARLY_RAMOOPS_FULL_SZ	0x00200000UL /* 2 MiB */
#define PERSISTENT_RAM_SIG	0x43474244U  /* "DBGC" */

struct early_pram_buf {
	u32 sig;
	u32 start;
	u32 size;
	u8 data[];
};

static struct early_pram_buf *early_buf;
static struct early_pram_buf __iomem *wc_buf;
static u32 pram_cap;
static u32 pram_pos;
static u32 pram_len;

static inline void clean_dcache_line(const void *addr)
{
	asm volatile("dc cvac, %0" : : "r" (addr) : "memory");
}

static void early_ramoops_write_common(struct console *con, const char *s,
				       unsigned int count)
{
	unsigned int i;

	if (!count)
		return;

	if (wc_buf) {
		for (i = 0; i < count; i++) {
			writeb(s[i], &wc_buf->data[pram_pos]);
			pram_pos++;
			if (pram_pos >= pram_cap)
				pram_pos = 0;
			if (pram_len < pram_cap)
				pram_len++;
		}
		writel((pram_len == pram_cap) ? pram_pos : 0, &wc_buf->start);
		writel(pram_len, &wc_buf->size);
		wmb();
		return;
	}

	if (early_buf) {
		for (i = 0; i < count; i++) {
			u8 *dst = &early_buf->data[pram_pos];
			*dst = s[i];
			clean_dcache_line(dst);
			pram_pos++;
			if (pram_pos >= pram_cap)
				pram_pos = 0;
			if (pram_len < pram_cap)
				pram_len++;
		}
		early_buf->start = (pram_len == pram_cap) ? pram_pos : 0;
		early_buf->size = pram_len;
		clean_dcache_line(early_buf);
		dsb(sy);
	}
}

static int __init early_ramoops_setup(struct earlycon_device *dev,
				      const char *opt)
{
	u32 existing_size = 0;

	early_buf = (struct early_pram_buf *)
		early_memremap(EARLY_RAMOOPS_ADDR, EARLY_RAMOOPS_EARLY_SZ);
	if (!early_buf)
		return -ENOMEM;

	pram_cap = EARLY_RAMOOPS_EARLY_SZ - sizeof(struct early_pram_buf);
	/* Preserve pre-earlycon messages (uniLoader / setup_arch checkpoints) */
	if (early_buf->sig == PERSISTENT_RAM_SIG &&
	    early_buf->start == 0 &&
	    early_buf->size < pram_cap &&
	    early_buf->size < 4096) {
		existing_size = early_buf->size;
	} else {
		early_buf->sig = PERSISTENT_RAM_SIG;
		early_buf->start = 0;
		early_buf->size = 0;
		clean_dcache_line(early_buf);
		dsb(sy);
	}

	pram_pos = existing_size;
	pram_len = existing_size;

	dev->con->write = early_ramoops_write_common;
	return 0;
}
EARLYCON_DECLARE(earlyramoops, early_ramoops_setup);

static void __init mt6993_set_wdt_fastboot_mode(void)
{
	void __iomem *rgu = ioremap(0x1c010000UL, 0x100);
	u32 val;

	if (!rgu)
		return;

	/* Temporary bringup helper: route warm WDT reset straight into fastboot. */
	val = (readl(rgu + 0x24) & ~0xfU) | 0x3U;
	writel(val, rgu + 0x24);
	wmb();
	pr_info("mt6993_early_ramoops: armed NONRST_REG2=0x%x\n",
		readl(rgu + 0x24));
	iounmap(rgu);
}

static int __init mt6993_early_ramoops_init(void)
{
	struct early_pram_buf __iomem *new_buf;

	new_buf = (struct early_pram_buf __iomem *)
		ioremap_wc(EARLY_RAMOOPS_ADDR, EARLY_RAMOOPS_FULL_SZ);
	if (!new_buf)
		return -ENOMEM;

	if (early_buf) {
		early_memunmap(early_buf, EARLY_RAMOOPS_EARLY_SZ);
		early_buf = NULL;
	} else {
		pram_pos = 0;
		pram_len = 0;
		writel(PERSISTENT_RAM_SIG, &new_buf->sig);
		writel(0, &new_buf->start);
		writel(0, &new_buf->size);
		wmb();
	}

	pram_cap = EARLY_RAMOOPS_FULL_SZ - sizeof(struct early_pram_buf);
	wc_buf = new_buf;
	pr_info("mt6993_early_ramoops: switched to ioremap_wc (%u bytes)\n",
		pram_cap);
	mt6993_set_wdt_fastboot_mode();
	return 0;
}
console_initcall(mt6993_early_ramoops_init);
