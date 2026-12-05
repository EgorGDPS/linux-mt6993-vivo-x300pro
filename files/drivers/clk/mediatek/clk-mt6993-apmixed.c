// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2025 MediaTek Inc.
 * MT6993 AP/VLP PLL controllers (read-only / fenc-status safe wrapper).
 */

#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include "clk-mtk.h"
#include "clk-pll.h"

#define MT6993_PLL_FMAX		(3800UL * MHZ)
#define MT6993_PLL_FMIN		(1500UL * MHZ)
#define MT6993_INTEGER_BITS	8

static struct clk_ops mt6993_pll_fenc_ro_ops;

#define PLL_FENC_RO(_name, _pcw_reg, _pcwbits) {		\
	.id = CLK_APMIXED_PLL,					\
	.name = _name,						\
	.reg = 0x008,						\
	.fenc_sta_ofs = 0x034,					\
	.fenc_sta_bit = 4,					\
	.flags = PLL_AO,					\
	.fmax = MT6993_PLL_FMAX,				\
	.fmin = MT6993_PLL_FMIN,				\
	.pd_reg = 0x00c,					\
	.pd_shift = 24,						\
	.pcw_reg = _pcw_reg,					\
	.pcw_shift = 0,						\
	.pcwbits = _pcwbits,					\
	.pcwibits = MT6993_INTEGER_BITS,			\
	.ops = &mt6993_pll_fenc_ro_ops,				\
}

static const struct mtk_pll_data mainpll_plls[] = {
	PLL_FENC_RO("mainpll", 0x00c, 22),
};

static const struct mtk_pll_data univpll_plls[] = {
	PLL_FENC_RO("univpll", 0x00c, 22),
};

static const struct mtk_pll_data msdcpll_plls[] = {
	PLL_FENC_RO("msdcpll", 0x00c, 22),
};

static const struct mtk_pll_data emipll_plls[] = {
	PLL_FENC_RO("emipll", 0x00c, 22),
};

static const struct mtk_pll_data apll1_plls[] = {
	PLL_FENC_RO("apll1", 0x03c, 32),
};

static const struct mtk_pll_data apll2_plls[] = {
	PLL_FENC_RO("apll2", 0x03c, 32),
};

static int clk_mt6993_apmixed_probe(struct platform_device *pdev)
{
	const struct mtk_pll_data *pll = device_get_match_data(&pdev->dev);
	struct clk_hw_onecell_data *clk_data;
	int r;

	if (!pll)
		return -EINVAL;

	/*
	 * Use read-only hardware fenc check + rate calculation and leave
	 * ATF/bootloader PLL power state untouched (no en_set_reg writes).
	 */
	if (!mt6993_pll_fenc_ro_ops.recalc_rate) {
		mt6993_pll_fenc_ro_ops.is_prepared = mtk_pll_fenc_clr_set_ops.is_prepared;
		mt6993_pll_fenc_ro_ops.recalc_rate = mtk_pll_fenc_clr_set_ops.recalc_rate;
	}

	clk_data = mtk_alloc_clk_data(1);
	if (!clk_data)
		return -ENOMEM;

	r = mtk_clk_register_plls(&pdev->dev, pll, 1, clk_data);
	if (r)
		goto err_free;

	r = of_clk_add_hw_provider(pdev->dev.of_node, of_clk_hw_onecell_get,
				   clk_data);
	if (r)
		goto err_unreg;

	platform_set_drvdata(pdev, clk_data);
	return 0;

err_unreg:
	mtk_clk_unregister_plls(pll, 1, clk_data);
err_free:
	mtk_free_clk_data(clk_data);
	return r;
}

static void clk_mt6993_apmixed_remove(struct platform_device *pdev)
{
	const struct mtk_pll_data *pll = device_get_match_data(&pdev->dev);
	struct clk_hw_onecell_data *clk_data = platform_get_drvdata(pdev);

	of_clk_del_provider(pdev->dev.of_node);
	mtk_clk_unregister_plls(pll, 1, clk_data);
	mtk_free_clk_data(clk_data);
}

static const struct of_device_id of_match_clk_mt6993_apmixed[] = {
	{ .compatible = "mediatek,mt6993-mainpll_ctrl", .data = mainpll_plls },
	{ .compatible = "mediatek,mt6993-univpll_ctrl", .data = univpll_plls },
	{ .compatible = "mediatek,mt6993-msdcpll_ctrl", .data = msdcpll_plls },
	{ .compatible = "mediatek,mt6993-emipll_ctrl", .data = emipll_plls },
	{ .compatible = "mediatek,mt6993-apll1_ctrl", .data = apll1_plls },
	{ .compatible = "mediatek,mt6993-apll2_ctrl", .data = apll2_plls },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6993_apmixed);

static struct platform_driver clk_mt6993_apmixed_drv = {
	.probe = clk_mt6993_apmixed_probe,
	.remove = clk_mt6993_apmixed_remove,
	.driver = {
		.name = "clk-mt6993-apmixed",
		.of_match_table = of_match_clk_mt6993_apmixed,
	},
};
static int __init clk_mt6993_apmixed_init(void)
{
	return platform_driver_register(&clk_mt6993_apmixed_drv);
}
subsys_initcall(clk_mt6993_apmixed_init);

MODULE_DESCRIPTION("MediaTek MT6993 AP/VLP PLL controllers driver");
MODULE_LICENSE("GPL");
