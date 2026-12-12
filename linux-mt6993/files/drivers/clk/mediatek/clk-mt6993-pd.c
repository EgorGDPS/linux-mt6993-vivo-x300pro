// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2025 MediaTek Inc.
 */

#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs ap_pd_cg_regs_0 = {
	.set_ofs = 0x0,
	.clr_ofs = 0x0,
	.sta_ofs = 0x12900,
};

static const struct mtk_gate_regs ap_hwv_regs_0 = {
	.set_ofs = 0x20700,
	.clr_ofs = 0x20704,
	.sta_ofs = 0x1132c,
};

#define GATE_HWV_AP_PD(_id, _name, _parent, _shift) {		\
	.id = _id,						\
	.name = _name,						\
	.parent_name = _parent,					\
	.regs = &ap_pd_cg_regs_0,				\
	.hwv_regs = &ap_hwv_regs_0,				\
	.shift = _shift,					\
	.ops = &mtk_clk_gate_hwv_ops_setclr_inv,		\
}

static const struct mtk_fixed_factor ap_pd_factors[] = {
	FACTOR_FLAGS(CLK_PD_AP_CONN_CONNSYS, "conn_connsys", "conn", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_SSUSB_P0_SSUSB, "ssusb_p0_ssusb", "ssusb_p0", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_SSUSB_DP_PHY_P0_SSUSB, "ssusb_dp_phy_p0_ssusb", "ssusb_dp_phy_p0", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_PEXTP_MAC0_PEXTP, "pextp_mac0_pextp", "pextp_mac0", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_PEXTP_MAC1_PEXTP, "pextp_mac1_pextp", "pextp_mac1", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_PEXTP_PHY0_PEXTP, "pextp_phy0_pextp", "pextp_phy0", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_PEXTP_PHY1_PEXTP, "pextp_phy1_pextp", "pextp_phy1", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_ADSP_AO_ADSP_AO, "adsp_ao_adsp_ao", "adsp_ao", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_ADSP_INFRA_ADSP_INFRA, "adsp_infra_adsp_infra", "adsp_infra", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_AUDIO_AUDIO, "audio_audio", "audio", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_ADSP_TOP_ADSP_TOP, "adsp_top_adsp_top", "adsp_top", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PD_AP_SSRSYS_SSR, "ssrsys_ssr", "ssrsys", 1, 1, CLK_SET_RATE_PARENT),
};

static const struct mtk_gate ap_pd_clks[] = {
	GATE_HWV_AP_PD(CLK_PD_AP_CONN, "conn", NULL, 18),
	GATE_HWV_AP_PD(CLK_PD_AP_SSUSB_P0, "ssusb_p0", NULL, 14),
	GATE_HWV_AP_PD(CLK_PD_AP_SSUSB_DP_PHY_P0, "ssusb_dp_phy_p0", "ssusb_p0", 15),
	GATE_HWV_AP_PD(CLK_PD_AP_PEXTP_MAC0, "pextp_mac0", NULL, 16),
	GATE_HWV_AP_PD(CLK_PD_AP_PEXTP_MAC1, "pextp_mac1", NULL, 9),
	GATE_HWV_AP_PD(CLK_PD_AP_PEXTP_PHY0, "pextp_phy0", "pextp_mac0", 17),
	GATE_HWV_AP_PD(CLK_PD_AP_PEXTP_PHY1, "pextp_phy1", "pextp_mac1", 10),
	GATE_HWV_AP_PD(CLK_PD_AP_ADSP_AO, "adsp_ao", NULL, 3),
	GATE_HWV_AP_PD(CLK_PD_AP_ADSP_INFRA, "adsp_infra", "adsp_ao", 2),
	GATE_HWV_AP_PD(CLK_PD_AP_AUDIO, "audio", "adsp_ao", 0),
	GATE_HWV_AP_PD(CLK_PD_AP_ADSP_TOP, "adsp_top", "adsp_infra", 1),
	GATE_HWV_AP_PD(CLK_PD_AP_SSRSYS, "ssrsys", NULL, 11),
};

static const struct mtk_clk_desc ap_pd_desc = {
	.clks = ap_pd_clks,
	.num_clks = ARRAY_SIZE(ap_pd_clks),
	.factor_clks = ap_pd_factors,
	.num_factor_clks = ARRAY_SIZE(ap_pd_factors),
};

static const struct of_device_id of_match_clk_mt6993_pd[] = {
	{ .compatible = "mediatek,mt6993-ap_pd_clk", .data = &ap_pd_desc },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6993_pd);

static struct platform_driver clk_mt6993_pd_drv = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6993-pd",
		.of_match_table = of_match_clk_mt6993_pd,
	},
};
static int __init clk_mt6993_pd_init(void)
{
	return platform_driver_register(&clk_mt6993_pd_drv);
}
subsys_initcall(clk_mt6993_pd_init);

MODULE_DESCRIPTION("MediaTek MT6993 AP power-domain clocks driver");
MODULE_LICENSE("GPL");
