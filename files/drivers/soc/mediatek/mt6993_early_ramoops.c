// SPDX-License-Identifier: GPL-2.0
/*
 * Early ramoops console for MT6993 bringup.
 * Writes printk() directly to 0xaec00000 (persistent_ram_buffer)
 * starting at console_initcall(), before init_IRQ()/time_init()/smp_init().
 */

#include <linux/console.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <asm/barrier.h>

#define EARLY_RAMOOPS_ADDR	0xaec00000UL
#define EARLY_RAMOOPS_SIZE	0x00200000UL
#define PERSISTENT_RAM_SIG	0x43474244U /* "DBGC" */

struct early_pram_buf {
	u32 sig;
	u32 start;
	u32 size;
	u8 data[];
};

static struct early_pram_buf __iomem *pram_buf;
static u32 pram_cap;
static u32 pram_pos;
static u32 pram_len;

static void early_ramoops_write(struct console *con, const char *s,
				unsigned int count)
{
	unsigned int i;

	if (!pram_buf || !count)
		return;

	for (i = 0; i < count; i++) {
		writeb(s[i], &pram_buf->data[pram_pos]);
		pram_pos++;
		if (pram_pos >= pram_cap)
			pram_pos = 0;
		if (pram_len < pram_cap)
			pram_len++;
	}

	writel((pram_len == pram_cap) ? pram_pos : 0, &pram_buf->start);
	writel(pram_len, &pram_buf->size);
	wmb();
}

static struct console early_ramoops_con = {
	.name	= "earlyramoops",
	.write	= early_ramoops_write,
	.flags	= CON_PRINTBUFFER | CON_ENABLED,
	.index	= -1,
};

static int __init mt6993_early_ramoops_init(void)
{
	pram_buf = (struct early_pram_buf __iomem *)
		ioremap_wc(EARLY_RAMOOPS_ADDR, EARLY_RAMOOPS_SIZE);
	if (!pram_buf)
		return -ENOMEM;

	pram_cap = EARLY_RAMOOPS_SIZE - sizeof(struct early_pram_buf);
	pram_pos = 0;
	pram_len = 0;

	writel(PERSISTENT_RAM_SIG, &pram_buf->sig);
	writel(0, &pram_buf->start);
	writel(0, &pram_buf->size);
	wmb();

	register_console(&early_ramoops_con);
	pr_info("mt6993_early_ramoops: registered at 0x%lx (%u bytes)\n",
		EARLY_RAMOOPS_ADDR, pram_cap);
	return 0;
}
console_initcall(mt6993_early_ramoops_init);
