// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2025 MediaTek Inc.
 * Copyright (c) 2026 vivo X300 Pro mainline bringup
 *
 * MT6993 GPU MFG PLL clock controllers (read-only status/rate wrapper;
 * GPUEB firmware owns MFGPLL enable/frequency scaling).
 */

#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include "clk-mtk.h"
#include "clk-pll.h"

#define MFGPLL_CON0		0x008
#define MFGPLL_CON1		0x00c

#define MT6993_PLL_FMAX		(3800UL * MHZ)
#define MT6993_PLL_FMIN		(1500UL * MHZ)
#define MT6993_INTEGER_BITS	8

static struct clk_ops mt6993_mfg_pll_ro_ops;

#define MFG_PLL_RO(_id, _name) {				\
	.id = _id,						\
	.name = _name,						\
	.reg = MFGPLL_CON0,					\
	.en_reg = MFGPLL_CON0,					\
	.pll_en_bit = 0,					\
	.flags = PLL_PARENT_EN,					\
	.fmax = MT6993_PLL_FMAX,				\
	.fmin = MT6993_PLL_FMIN,				\
	.pd_reg = MFGPLL_CON1,					\
	.pd_shift = 24,						\
	.pcw_reg = MFGPLL_CON1,					\
	.pcw_shift = 0,						\
	.pcwbits = 22,						\
	.pcwibits = MT6993_INTEGER_BITS,			\
	.parent_name = "mfg_eb",				\
	.ops = &mt6993_mfg_pll_ro_ops,				\
}

static const struct mtk_pll_data mfg_ao_plls[] = {
	MFG_PLL_RO(CLK_MFG_AO_MFGPLL, "mfgpll"),
};

static const struct mtk_pll_data mfgsc0_ao_plls[] = {
	MFG_PLL_RO(CLK_MFGSC0_AO_MFGPLL_SC0, "mfgpll-sc0"),
};

static int clk_mt6993_mfg_probe(struct platform_device *pdev)
{
	const struct mtk_pll_data *plls = of_device_get_match_data(&pdev->dev);
	struct clk_hw_onecell_data *clk_data;
	int r;

	if (!plls)
		return -EINVAL;

	if (!mt6993_mfg_pll_ro_ops.recalc_rate) {
		mt6993_mfg_pll_ro_ops.is_prepared = mtk_pll_is_prepared;
		mt6993_mfg_pll_ro_ops.recalc_rate = mtk_pll_recalc_rate;
	}

	clk_data = mtk_alloc_clk_data(1);
	if (!clk_data)
		return -ENOMEM;

	r = mtk_clk_register_plls(&pdev->dev, plls, 1, clk_data);
	if (r)
		goto err_free;

	r = of_clk_add_hw_provider(pdev->dev.of_node, of_clk_hw_onecell_get,
				   clk_data);
	if (r)
		goto err_unreg;

	platform_set_drvdata(pdev, clk_data);
	return 0;

err_unreg:
	mtk_clk_unregister_plls(plls, 1, clk_data);
err_free:
	mtk_free_clk_data(clk_data);
	return r;
}

static void clk_mt6993_mfg_remove(struct platform_device *pdev)
{
	const struct mtk_pll_data *plls = of_device_get_match_data(&pdev->dev);
	struct clk_hw_onecell_data *clk_data = platform_get_drvdata(pdev);

	of_clk_del_provider(pdev->dev.of_node);
	mtk_clk_unregister_plls(plls, 1, clk_data);
	mtk_free_clk_data(clk_data);
}

static const struct of_device_id of_match_clk_mt6993_mfg[] = {
	{ .compatible = "mediatek,mt6993-mfgpll-pll-ctrl", .data = mfg_ao_plls },
	{ .compatible = "mediatek,mt6993-mfgpll-sc0-pll-ctrl", .data = mfgsc0_ao_plls },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6993_mfg);

static struct platform_driver clk_mt6993_mfg_drv = {
	.probe = clk_mt6993_mfg_probe,
	.remove = clk_mt6993_mfg_remove,
	.driver = {
		.name = "clk-mt6993-mfg",
		.of_match_table = of_match_clk_mt6993_mfg,
	},
};

static int __init clk_mt6993_mfg_init(void)
{
	return platform_driver_register(&clk_mt6993_mfg_drv);
}
subsys_initcall(clk_mt6993_mfg_init);

MODULE_DESCRIPTION("MediaTek MT6993 GPU MFG clocks driver");
MODULE_LICENSE("GPL");
