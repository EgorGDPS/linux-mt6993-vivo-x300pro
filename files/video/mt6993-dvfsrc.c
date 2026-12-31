// SPDX-License-Identifier: GPL-2.0-only
/*
 * DVFSRC of the MT6993: hardware that sets the core voltage and the memory speed of the whole phone to the highest of all requests.
 * Without it they stay where the boot loader left them, and VCP's requests for the video encoder (832 MHz) time out.
 * The secure firmware holds the tables; here it is only started, and a floor kept for everything in Linux that does not ask.
 */
#include <linux/arm-smccc.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/suspend.h>

#define SIP_VCORE	0xc2000506	/* 0 = set up, 1 = start */
#define BASE		0x1c100000
#define REQUEST		0x18		/* bits 12-15 memory (0-10), 4-6 core voltage (0-5), 0-3 memory controller (0-5) */
#define CURRENT		0x5f0		/* place in the table, 0 = everything at the top, 50 = Android at rest */
#define ASLEEP		0x2001		/* what Android asks for at rest */
#define ENABLED		0x80000000

static void __iomem *regs;
static bool started;
static uint floor = 0x4013;

static int set_floor(const char *val, const struct kernel_param *kp)
{
	uint v;
	int ret = kstrtouint(val, 0, &v);

	if (ret)
		return ret;
	if (v & ~0xf07f || v >> 12 > 10 || (v >> 4 & 7) > 5 || (v & 15) > 5)
		return -EINVAL;
	floor = v;
	if (started)
		writel(v, regs + REQUEST);
	return 0;
}

static int get_level(char *buf, const struct kernel_param *kp) { return sysfs_emit(buf, "%u\n", started ? readl(regs + CURRENT) : 0); }

static const struct kernel_param_ops floor_ops = { .set = set_floor, .get = param_get_uint };
static const struct kernel_param_ops level_ops = { .get = get_level };
module_param_cb(floor, &floor_ops, &floor, 0644);
MODULE_PARM_DESC(floor, "lowest memory speed and core voltage");
module_param_cb(level, &level_ops, NULL, 0444);
MODULE_PARM_DESC(level, "present place in the table");

static int sleeping(struct notifier_block *nb, unsigned long what, void *p)
{
	if (what == PM_SUSPEND_PREPARE)
		writel(min(floor, (uint)ASLEEP), regs + REQUEST);
	else if (what == PM_POST_SUSPEND)
		writel(floor, regs + REQUEST);
	return NOTIFY_OK;
}

static struct notifier_block sleep_nb = { .notifier_call = sleeping };

static int __init dvfsrc_init(void)
{
	struct arm_smccc_res r = {};

	if (!of_machine_is_compatible("mediatek,mt6993"))
		return -ENODEV;
	regs = ioremap(BASE, 0x1000);
	if (!regs)
		return -ENOMEM;
	writel(floor, regs + REQUEST);			/* first of all: nothing may drop when it starts */
	if (!(readl(regs) & ENABLED))
		arm_smccc_smc(SIP_VCORE, 0, 0, 0, 0, 0, 0, 0, &r);
	if (!r.a0) {
		writel(floor, regs + REQUEST);
		arm_smccc_smc(SIP_VCORE, 1, 0, 0, 0, 0, 0, 0, &r);
	}
	if (r.a0 || !(readl(regs) & ENABLED)) {
		pr_err("mt6993-dvfsrc: the secure firmware did not start it (%ld)\n", (long)r.a0);
		iounmap(regs);
		return -EIO;
	}
	started = true;
	register_pm_notifier(&sleep_nb);
	pr_info("mt6993-dvfsrc: running, floor %x\n", floor);
	return 0;
}

/* it goes on running with the last floor */
static void __exit dvfsrc_exit(void)
{
	unregister_pm_notifier(&sleep_nb);
	iounmap(regs);
}

module_init(dvfsrc_init);
module_exit(dvfsrc_exit);
MODULE_DESCRIPTION("MT6993 core voltage and memory speed");
MODULE_LICENSE("GPL");
