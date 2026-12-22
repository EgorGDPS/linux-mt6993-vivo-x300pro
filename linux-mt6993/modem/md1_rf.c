// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6993 MD1 RF rails on MT6661 USID 5/6 (SPMI bus at 0x1c01a000).
 * Register map from stock mt6661-regulator.ko. Never writes a voltage.
 * action=read (default) | on | off
 * "on" follows ccci_md_all.ko md1_rf_voter_enable + md1_set_rf_pmic_lp;
 * run it after md1_bringup action=mtcmos and before action=letgo.
 * va10 boots enabled and must be switched off (production silicon).
 */
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/spmi.h>

struct rail { const char *name; u8 usid; u16 en, vsel; u8 mask; u32 min, step; };

static const struct rail rails[] = {
	{ "md-vmodem",   6, 0x1487, 0x0240, 0xff, 0, 5000 },
	{ "md-vsram",    5, 0x1707, 0x0245, 0xff, 0, 5000 },
	{ "md-vdigrf",   6, 0x1587, 0x0242, 0xff, 0, 5000 },
	{ "vs3-2",       6, 0x1687, 0x0244, 0xff, 0, 5000 },
	{ "vs2-2",       6, 0x1707, 0x0245, 0xff, 0, 5000 },
	{ "vsram-digrf", 6, 0x2087, 0x024b, 0x0f, 500000, 100000 },
	{ "vrfio12",     6, 0x1f87, 0x0248, 0x0f, 500000, 100000 },
	{ "vrfio18",     6, 0x20c7, 0x024c, 0x0f, 500000, 100000 },
	{ "va10",        6, 0x2047, 0x024a, 0x0f, 500000, 100000 },
	{ "vrf09",       6, 0x2107, 0x024e, 0x0f, 500000, 100000 },
	{ "vrf12",       6, 0x2147, 0x024f, 0x0f, 500000, 100000 },
	{ "vrf18",       6, 0x2007, 0x024d, 0x0f, 500000, 100000 },
};

static char *action = "read";
module_param(action, charp, 0444);

static struct spmi_device *pmic;

static int rd(u8 usid, u16 reg, u8 *v)
{
	pmic->usid = usid;
	return spmi_ext_register_readl(pmic, reg, v, 1);
}

static int wr(u8 usid, u16 reg, u8 v)
{
	int ret;

	pmic->usid = usid;
	ret = spmi_ext_register_writel(pmic, reg, &v, 1);
	pr_info("md1_rf: write usid%u 0x%04x=0x%02x ret=%d\n", usid, reg, v, ret);
	return ret;
}

/* Bucks have SET (+1) / CLR (+2) registers; LDOs are read-modify-write. */
static int rail_set(const char *name, bool on)
{
	const struct rail *r = rails;
	u8 v;
	int ret;

	while (strcmp(r->name, name))
		r++;
	if (r->step == 5000) {
		ret = wr(r->usid, r->en + (on ? 1 : 2), 1);
	} else {
		ret = rd(r->usid, r->en, &v);
		if (!ret)
			ret = wr(r->usid, r->en, on ? v | 1 : v & ~1);
	}
	usleep_range(300, 500);
	if (!ret)
		ret = rd(r->usid, r->en, &v);
	if (!ret && !!(v & 1) != on)
		ret = -EIO;
	pr_info("md1_rf: %s %s -> en=0x%02x ret=%d\n", name, on ? "on" : "off", v, ret);
	return ret;
}

static int lp(unsigned long step)
{
	struct arm_smccc_res res = {};

	pr_info("md1_rf: smc(0x06,0x0a,%lu)\n", step);
	arm_smccc_smc(0xc2000505UL, 0x06, 0x0a, step, 0, 0, 0, 0, &res);
	pr_info("md1_rf: smc(0x06,0x0a,%lu) a0=0x%lx\n", step, res.a0);
	return res.a0 == step ? 0 : -EIO;	/* stock checks a0 == step */
}

#define TRY(x) do { int e = (x); if (e) return e; } while (0)

static int rf_on(void)
{
	u8 v;

	TRY(wr(3, 0x1788, 8));		/* VS1 voter */
	TRY(wr(6, 0x1808, 8));		/* VS2_2 voter */
	TRY(wr(6, 0x1788, 8));		/* VS3_2 voter */
	TRY(rail_set("md-vmodem", true));
	TRY(rail_set("md-vdigrf", true));
	TRY(rail_set("vs3-2", true));
	TRY(rail_set("vs2-2", true));
	TRY(lp(1));
	udelay(200);
	TRY(rail_set("vsram-digrf", true));
	TRY(rail_set("vrfio12", true));
	/*
	 * As stock md1_set_rf_pmic_lp: va10 (LN60_7) is only enabled on sw_ver 0
	 * silicon. This phone is sw_ver 1, where it is switched off; leaving it on
	 * trips its over-current protection and the PMIC resets the phone.
	 */
	TRY(rail_set("va10", false));
	TRY(lp(2));
	udelay(200);
	TRY(rail_set("vrfio18", true));
	TRY(lp(3));
	udelay(500);
	TRY(rd(6, 0x0190, &v));
	TRY(wr(6, 0x0190, v & 0xef));
	TRY(lp(4));
	TRY(wr(6, 0x0190, v | 0x10));
	TRY(rail_set("vrf09", true));
	TRY(rail_set("vrf12", true));
	TRY(rail_set("vrf18", true));
	TRY(lp(5));
	udelay(200);
	return 0;
}

/* Only the rails that were off at boot */
static void rf_off(void)
{
	static const char * const n[] = { "vrf18", "vrf12", "vrf09", "vrfio18",
		"vrfio12", "vsram-digrf", "vs2-2", "md-vdigrf" };
	int i;

	for (i = 0; i < ARRAY_SIZE(n); i++)
		rail_set(n[i], false);
}

static int __init md1_rf_init(void)
{
	struct device_node *np;
	struct spmi_device *real, *tmp;
	int i, ret = 0;

	np = of_find_node_by_path("/soc/spmi-arbiter@1c018000/spmi@2000/pmic@4");
	real = np ? spmi_find_device_by_of_node(np) : NULL;
	of_node_put(np);
	if (!real)
		return -ENODEV;
	tmp = kmemdup(real, sizeof(*real), GFP_KERNEL);
	if (!tmp) {
		put_device(&real->dev);
		return -ENOMEM;
	}

	pmic = tmp;
	if (!strcmp(action, "on"))
		ret = rf_on();
	else if (!strcmp(action, "off"))
		rf_off();
	if (ret)
		pr_err("md1_rf: sequence failed: %d\n", ret);

	for (i = 0; i < ARRAY_SIZE(rails); i++) {
		const struct rail *r = &rails[i];
		u8 en = 0, vs = 0;
		int e1, e2;

		tmp->usid = r->usid;
		e1 = spmi_ext_register_readl(tmp, r->en, &en, 1);
		e2 = spmi_ext_register_readl(tmp, r->vsel, &vs, 1);
		pr_info("md1_rf: %-11s usid%u en=0x%02x(%s) vsel=0x%02x ~%u uV err=%d,%d\n",
			r->name, r->usid, en, en & 1 ? "ON" : "off", vs,
			r->min + (vs & r->mask) * r->step, e1, e2);
	}
	kfree(tmp);
	put_device(&real->dev);
	return ret;
}

static void __exit md1_rf_exit(void) { }
module_init(md1_rf_init);
module_exit(md1_rf_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6993 MD1 RF rail probe");
