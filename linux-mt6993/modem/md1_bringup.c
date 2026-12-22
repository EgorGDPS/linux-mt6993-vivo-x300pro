// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 MD1 (Cellular Modem) Stage 1 Power-On & Boot Driver
 * Exact bare-metal sequence extracted from bl2_ext.bin (0x85ad4..0x86274)
 * + ATF SMC 0xc2000505 (MTK_SIP_KERNEL_CCCI_CONTROL) from ccci_md_all.ko.
 *
 * Zero flash/nvdata writes!
 * module param `action`:
 *   status - read-only bootup_status, sleep status, and SPM/CKSYS/EMI regs
 *   boot   - power on MD1 MTCMOS, clear EMI bus protect, release boot vector, poll boot0/boot1
 *   off    - power off MD1 cleanly
 *   clkreq - SMC CCIF_CLK_REQUEST (before power-on); clkrel releases it
 */

#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/string.h>

#define MTK_SIP_KERNEL_CCCI_CONTROL	0xc2000505UL

#define CKSYS_TOP_PHYS			0x1c210000ULL
#define SPM_MD1_PWR_CON_PHYS		0x1c004e00ULL
#define EMI_PROT1_BASE_PHYS		0x1431c000ULL
#define EMI_PROT2_BASE_PHYS		0x11044000ULL
#define EMI_PROT3_BASE_PHYS		0x11084000ULL
#define MD_BOOT_VEC_EN_PHYS		0x21b20300ULL

static char *action = "status";
module_param(action, charp, 0444);

static void ccci_smc(const char *tag, u64 a1, u64 a2, u64 a3, struct arm_smccc_res *out)
{
	struct arm_smccc_res res = {};

	arm_smccc_smc(MTK_SIP_KERNEL_CCCI_CONTROL, a1, a2, a3, 0, 0, 0, 0, &res);
	pr_info("md1_bringup: %-16s (0x%llx,0x%llx,0x%llx) -> a0=0x%lx a1=0x%lx a2=0x%lx\n",
		tag, a1, a2, a3, res.a0, res.a1, res.a2);
	if (out)
		*out = res;
}

static int __init md1_bringup_init(void)
{
	void __iomem *cksys = ioremap(CKSYS_TOP_PHYS, 0x1000);
	void __iomem *pwr = ioremap(SPM_MD1_PWR_CON_PHYS & ~0xfffULL, 0x1000);
	void __iomem *prot1 = ioremap(EMI_PROT1_BASE_PHYS, 0x1000);
	void __iomem *prot2 = ioremap(EMI_PROT2_BASE_PHYS, 0x1000);
	void __iomem *prot3 = ioremap(EMI_PROT3_BASE_PHYS, 0x1000);
	void __iomem *md_pwr_con;
	void __iomem *boot_vec = NULL;
	struct arm_smccc_res res = {};
	u32 val;
	int i, ret;

	if (!cksys || !pwr || !prot1 || !prot2 || !prot3) {
		pr_err("md1_bringup: ioremap failed\n");
		ret = -ENOMEM;
		goto out;
	}
	md_pwr_con = pwr + (SPM_MD1_PWR_CON_PHYS & 0xfffULL);

	pr_info("md1_bringup: action=%s cksys=0x%08x pwr_con=0x%08x prot=[0x%x,0x%x,0x%x]\n",
		action, readl(cksys), readl(md_pwr_con),
		readl(prot1 + 0x00c), readl(prot2 + 0x08c), readl(prot3 + 0x08c));
	ccci_smc("pre_boot_sta", 0x06, 0x04, 0, NULL);
	ccci_smc("pre_is_sleep", 0x05, 0x04, 0, NULL);

	if (!strcmp(action, "status")) {
		ret = 0;
		goto out;
	}

	/* CCIF_CLK_REQUEST / RELEASE: stock calls these around fsm_routine_start */
	if (!strcmp(action, "clkreq") || !strcmp(action, "clkrel")) {
		bool req = !strcmp(action, "clkreq");

		ccci_smc(req ? "ccif_clk_req" : "ccif_clk_rel", req ? 0x0e : 0x0f, 0, 0, NULL);
		ret = 0;
		goto out;
	}

	if (!strcmp(action, "off")) {
		ccci_smc("flight_mode(1)", 0x07, 1, 0, NULL);
		ccci_smc("pwr_off_10", 0x10, 0, 0, NULL);
		writel(readl(md_pwr_con) & ~BIT(2), md_pwr_con);
		writel(readl(cksys) | 0x300U, cksys);
		msleep(2);
		ccci_smc("pwr_off_13_0", 0x13, 0, 0, NULL);
		ccci_smc("pwr_off_13_1", 0x13, 1, 0, NULL);
		ccci_smc("pwr_off_14_0", 0x14, 0, 0, NULL);
		pr_info("md1_bringup: after off: cksys=0x%08x pwr_con=0x%08x\n",
			readl(cksys), readl(md_pwr_con));
		ret = 0;
		goto out;
	}

	if (!strcmp(action, "letgo")) {
		ccci_smc("let_md_go", 0x06, 0x00, 0, NULL);
		for (i = 0; i < 20; i++) {
			msleep(100);
			arm_smccc_smc(MTK_SIP_KERNEL_CCCI_CONTROL, 0x06, 0x04, 0, 0, 0, 0, 0, &res);
			pr_info("md1_bringup: poll[%02d] a0=0x%lx boot0=0x%lx boot1=0x%lx\n",
				i, res.a0, res.a1, res.a2);
			if (res.a1 == 0x544300f0UL || res.a1 == 0x544300f1UL) {
				pr_info("md1_bringup: SUCCESS! MD1 BOOTED: boot0=0x%lx boot1=0x%lx\n",
					res.a1, res.a2);
				break;
			}
		}
		ret = 0;
		goto out;
	}

	if (!strcmp(action, "mtcmos") || !strcmp(action, "boot")) {
		/* Step 1: ATF pre-power SMCs */
		ccci_smc("flight_mode(0)", 0x07, 0, 0, NULL);
		ccci_smc("pwr_on_14_1", 0x14, 1, 0, NULL);
		ccci_smc("pwr_on_11_0", 0x11, 0, 0, NULL);

		/* Step 2: bl2_ext exact sequence: clear md1_clk_mod [9:8] */
		val = readl(cksys);
		writel(val & ~0x300U, cksys);
		wmb();

		/* Step 3: Enable MD1 MTCMOS (SPM_MD1_PWR_CON BIT(2)) & wait PWR_ACK (BIT(30)) */
		val = readl(md_pwr_con);
		writel(val | BIT(2), md_pwr_con);
		wmb();
		ret = readl_poll_timeout(md_pwr_con, val, val & BIT(30), 100, 100000);
		pr_info("md1_bringup: MTCMOS pwr_con=0x%08x (ret=%d)\n", val, ret);
		if (ret)
			goto out;

		/* Step 4: Clear all 3 EMI bus protect latches (exact bl2_ext sequence) */
		writel(0x3U, prot1 + 0x008);
		ret = readl_poll_timeout(prot1 + 0x00c, val, !(val & 0x3U), 10, 10000);
		pr_info("md1_bringup: prot1=0x%08x (ret=%d)\n", val, ret);

		writel(0x6U, prot2 + 0x0b0c);
		ret = readl_poll_timeout(prot2 + 0x08c, val, !(val & 0x6U), 10, 10000);
		pr_info("md1_bringup: prot2=0x%08x (ret=%d)\n", val, ret);

		writel(0x6U, prot3 + 0x0b0c);
		ret = readl_poll_timeout(prot3 + 0x08c, val, !(val & 0x6U), 10, 10000);
		pr_info("md1_bringup: prot3=0x%08x (ret=%d)\n", val, ret);

		/* Step 5: ATF pre-boot config */
		ccci_smc("pwr_cfg_6_9_0", 0x06, 0x09, 0, NULL);
		ccci_smc("pwr_cfg_6_9_1", 0x06, 0x09, 1, NULL);
		ccci_smc("pre_boot_6_8", 0x06, 0x08, 0x1b51, NULL);
		ccci_smc("is_sleep", 0x05, 0x04, 0, NULL);

		if (!strcmp(action, "mtcmos")) {
			ret = 0;
			goto out;
		}

		/* Step 6: Only touch MD_BOOT_VEC_EN (0x21b20300) now that MTCMOS is ON! */
		boot_vec = ioremap(MD_BOOT_VEC_EN_PHYS & ~0xfffULL, 0x1000);
		if (!boot_vec) {
			pr_err("md1_bringup: ioremap boot_vec failed\n");
			ret = -ENOMEM;
			goto out;
		}
		pr_info("md1_bringup: boot_vec before=0x%08x\n",
			readl(boot_vec + (MD_BOOT_VEC_EN_PHYS & 0xfffULL)));
		writel(1U, boot_vec + (MD_BOOT_VEC_EN_PHYS & 0xfffULL));
		wmb();
		pr_info("md1_bringup: boot_vec after=0x%08x\n",
			readl(boot_vec + (MD_BOOT_VEC_EN_PHYS & 0xfffULL)));

		/* Step 7: Let MD go via ATF SMC too & poll boot status */
		ccci_smc("let_md_go", 0x06, 0x00, 0, NULL);
		for (i = 0; i < 20; i++) {
			msleep(100);
			arm_smccc_smc(MTK_SIP_KERNEL_CCCI_CONTROL, 0x06, 0x04, 0, 0, 0, 0, 0, &res);
			pr_info("md1_bringup: poll[%02d] a0=0x%lx boot0=0x%lx boot1=0x%lx\n",
				i, res.a0, res.a1, res.a2);
			if (res.a1 == 0x544300f0UL || res.a1 == 0x544300f1UL) {
				pr_info("md1_bringup: SUCCESS! MD1 BOOTED: boot0=0x%lx boot1=0x%lx\n",
					res.a1, res.a2);
				break;
			}
		}
		ret = 0;
		goto out;
	}

	ret = -EINVAL;
out:
	if (boot_vec)
		iounmap(boot_vec);
	if (prot3)
		iounmap(prot3);
	if (prot2)
		iounmap(prot2);
	if (prot1)
		iounmap(prot1);
	if (pwr)
		iounmap(pwr);
	if (cksys)
		iounmap(cksys);
	return ret;
}

static void __exit md1_bringup_exit(void)
{
}

module_init(md1_bringup_init);
module_exit(md1_bringup_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6993 MD1 Stage 1 Power-On & Boot Driver");
