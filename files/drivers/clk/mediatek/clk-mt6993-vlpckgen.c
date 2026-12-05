// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2025 MediaTek Inc.
 */

#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#include "clk-mtk.h"
#include "clk-mux.h"

static DEFINE_SPINLOCK(mt6993_clk_lock);

static const struct mtk_fixed_factor vlp_divs[] = {
	FACTOR(CLK_VLP_CLKSQ_CK, "cksys_vlp_clksq_ck", "clksq", 1, 1),
	FACTOR(CLK_VLP_F26M_CK, "cksys_vlp_f26m_ck", "clk26m", 1, 1),
	FACTOR(CLK_VLP_F26M_D2, "cksys_vlp_f26m_d2", "cksys_vlp_f26m_ck", 1, 2),
	FACTOR(CLK_VLP_OSC3, "cksys_vlp_osc3", "ulposc3", 1, 1),
	FACTOR(CLK_VLP_AUD_ENGEN1_CK, "cksys_vlp_aud_engen1_ck", "vlp_aud_engen1_sel", 1, 1),
	FACTOR(CLK_VLP_AUD_ENGEN2_CK, "cksys_vlp_aud_engen2_ck", "vlp_aud_engen2_sel", 1, 1),
	FACTOR(CLK_VLP_AUDIO_H_CK, "cksys_vlp_audio_h_ck", "vlp_audio_h_sel", 1, 1),
	FACTOR(CLK_VLP_SPU0_VLP_CK, "cksys_vlp_spu0_vlp_ck", "vlp_spu0_vlp_sel", 1, 1),
	FACTOR(CLK_VLP_DISP_PWM_CK, "cksys_vlp_disp_pwm_ck", "vlp_disp_pwm_sel", 1, 1),
	FACTOR(CLK_VLP_AUD_VLPWIRE, "cksys_vlp_aud_vlpwire", "cksys_vlp_clksq_ck", 1, 1),
	FACTOR(CLK_VLP_USB_VLPWIRE, "cksys_vlp_usb_vlpwire", "cksys_vlp_clksq_ck", 1, 1),
	FACTOR(CLK_VLP_ULPOSC_CK, "cksys_vlp_ulposc_ck", "cksys_osc", 1, 1),
};

static const char * const vlp_sspm_26m_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
};

static const char * const vlp_ulposc_sspm_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d2",
	"cksys_mainpll_d4_d2",
};

static const char * const vlp_sspm_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d5_d2",
	"cksys_osc_d2",
	"cksys_mainpll_d6",
};

static const char * const vlp_spm_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d8",
	"cksys_mainpll_d7_d4",
	"cksys_osc_d4",
};

static const char * const vlp_axi_vlp_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d7_d4",
	"cksys_osc_d4",
	"cksys_mainpll_d7_d2",
};

static const char * const vlp_noc_vlp_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_osc_d4",
	"cksys_mainpll_d9",
};

static const char * const vlp_pwm_vlp_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_clkrtc",
	"cksys_osc_d20",
	"cksys_osc_d8",
	"cksys_mainpll_d4_d8",
};

static const char * const vlp_dpsw_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d10",
	"cksys_osc_d7",
	"cksys_mainpll_d7_d4",
};

static const char * const vlp_ips_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d4",
};

static const char * const vlp_dpmsrdma_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d7_d2",
};

static const char * const vlp_vlp_pbus_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_osc_d2",
	"cksys_mainpll_d7",
};

static const char * const vlp_camtg0_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_univpll_192m_d32",
	"cksys_univpll_192m_d16",
	"cksys_vlp_f26m_d2",
	"cksys_osc_d40",
	"cksys_osc_d32",
	"cksys_univpll_192m_d10",
	"cksys_univpll_192m_d8",
	"cksys_univpll_d6_d16",
	"cksys_vlp_osc3",
	"cksys_osc_d20",
	"cksys_univpll_d6_d8",
};

static const char * const vlp_camtg2_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_univpll_192m_d32",
	"cksys_univpll_192m_d16",
	"cksys_vlp_f26m_d2",
	"cksys_osc_d40",
	"cksys_osc_d32",
	"cksys_univpll_192m_d10",
	"cksys_univpll_192m_d8",
	"cksys_univpll_d6_d16",
	"cksys_osc_d20",
	"cksys_univpll_d6_d8",
};

static const char * const vlp_aud_engen1_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_vlp_clksq_ck",
	"cksys_apll1_d8",
	"cksys_apll1_d4",
};

static const char * const vlp_aud_engen2_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_vlp_clksq_ck",
	"cksys_apll2_d8",
	"cksys_apll2_d4",
};

static const char * const vlp_aud_sw_engen1_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_vlp_clksq_ck",
	"cksys_apll1_d8",
};

static const char * const vlp_aud_sw_engen2_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_vlp_clksq_ck",
	"cksys_apll2_d8",
};

static const char * const vlp_aud_intbus_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_vlp_clksq_ck",
	"cksys_mainpll_d7_d4",
	"cksys_mainpll_d4_d4",
};

static const char * const vlp_audio_h_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_vlp_clksq_ck",
	"cksys_apll1_ck",
	"cksys_apll2_ck",
};

static const char * const vlp_usb_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d9",
	"cksys_osc_d2",
};

static const char * const vlp_spu0_vlp_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d7",
	"cksys_mainpll_d6",
	"cksys_mainpll_d5",
};

static const char * const vlp_scp_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_apll1_ck",
};

static const char * const vlp_scp_spi_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d7_d2",
	"cksys_mainpll_d5_d2",
};

static const char * const vlp_scp_iic_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d7_d2",
};

static const char * const vlp_scp_iic_hs_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d7_d2",
	"cksys_mainpll_d7",
};

static const char * const vlp_usb_mem_vlp_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d3",
};

static const char * const vlp_disp_pwm_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d32",
	"cksys_osc_d8",
	"cksys_univpll_d6_d4",
	"cksys_univpll_d5_d4",
	"cksys_osc_d4",
	"cksys_mainpll_d4_d4",
};

static const char * const vlp_pwrap_ulposc_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_osc_d10",
};

static const char * const vlp_spmi_m_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d32",
	"cksys_osc_d20",
	"cksys_osc_d10",
};
static const struct mtk_mux vlp_muxes[] = {
	MUX_CLR_SET_UPD(CLK_VLP_SSPM_26M_SEL, "vlp_sspm_26m_sel", vlp_sspm_26m_sel_parents,
		0x010, 0x014, 0x018, 0, 1,
		0x004, 0),
	MUX_CLR_SET_UPD(CLK_VLP_ULPOSC_SSPM_SEL, "vlp_ulposc_sspm_sel", vlp_ulposc_sspm_sel_parents,
		0x010, 0x014, 0x018, 8, 2,
		0x004, 1),
	MUX_CLR_SET_UPD(CLK_VLP_SSPM_SEL, "vlp_sspm_sel", vlp_sspm_sel_parents,
		0x010, 0x014, 0x018, 16, 3,
		0x004, 2),
	MUX_CLR_SET_UPD(CLK_VLP_SPM_SEL, "vlp_spm_sel", vlp_spm_sel_parents,
		0x010, 0x014, 0x018, 24, 2,
		0x004, 3),
	MUX_CLR_SET_UPD(CLK_VLP_AXI_VLP_SEL, "vlp_axi_vlp_sel", vlp_axi_vlp_sel_parents,
		0x020, 0x024, 0x028, 0, 3,
		0x004, 4),
	MUX_CLR_SET_UPD(CLK_VLP_NOC_VLP_SEL, "vlp_noc_vlp_sel", vlp_noc_vlp_sel_parents,
		0x020, 0x024, 0x028, 8, 2,
		0x004, 5),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_PWM_VLP_SEL, "vlp_pwm_vlp_sel", vlp_pwm_vlp_sel_parents,
		0x020, 0x024, 0x028, 16, 3, 23,
		0x004, 6, 0x270, 25),
	MUX_CLR_SET_UPD(CLK_VLP_SYSTIMER_26M_SEL, "vlp_systimer_26m_sel", vlp_sspm_26m_sel_parents,
		0x020, 0x024, 0x028, 24, 1,
		0x004, 7),
	MUX_CLR_SET_UPD(CLK_VLP_DPSW_SEL, "vlp_dpsw_sel", vlp_dpsw_sel_parents,
		0x030, 0x034, 0x038, 0, 2,
		0x004, 8),
	MUX_CLR_SET_UPD(CLK_VLP_DPSW_CENTRAL_SEL, "vlp_dpsw_central_sel", vlp_dpsw_sel_parents,
		0x030, 0x034, 0x038, 8, 2,
		0x004, 9),
	MUX_CLR_SET_UPD(CLK_VLP_SRCK_SEL, "vlp_srck_sel", vlp_sspm_26m_sel_parents,
		0x030, 0x034, 0x038, 16, 1,
		0x004, 10),
	MUX_CLR_SET_UPD(CLK_VLP_DVFSRC_SEL, "vlp_dvfsrc_sel", vlp_sspm_26m_sel_parents,
		0x030, 0x034, 0x038, 24, 1,
		0x004, 11),
	MUX_CLR_SET_UPD(CLK_VLP_DBG_ERR_VLP_26M_SEL, "vlp_dbg_err_vlp_26m_sel", vlp_sspm_26m_sel_parents,
		0x040, 0x044, 0x048, 8, 1,
		0x004, 13),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_IPS_SEL, "vlp_ips_sel", vlp_ips_sel_parents,
		0x040, 0x044, 0x048, 16, 2, 23,
		0x004, 14, 0x270, 17),
	MUX_CLR_SET_UPD(CLK_VLP_DPMSRDMA_SEL, "vlp_dpmsrdma_sel", vlp_dpmsrdma_sel_parents,
		0x040, 0x044, 0x048, 24, 1,
		0x004, 15),
	MUX_CLR_SET_UPD(CLK_VLP_VLP_PBUS_SEL, "vlp_vlp_pbus_sel", vlp_vlp_pbus_sel_parents,
		0x050, 0x054, 0x058, 0, 2,
		0x004, 16),
	MUX_CLR_SET_UPD(CLK_VLP_VLP_PBUS_26M_SEL, "vlp_vlp_pbus_26m_sel", vlp_sspm_26m_sel_parents,
		0x050, 0x054, 0x058, 8, 1,
		0x004, 17),
	MUX_CLR_SET_UPD(CLK_VLP_VCORE_PBUS_SEL, "vlp_vcore_pbus_sel", vlp_vlp_pbus_sel_parents,
		0x050, 0x054, 0x058, 16, 2,
		0x004, 18),
	MUX_CLR_SET_UPD(CLK_VLP_VCORE_PBUS_26M_SEL, "vlp_vcore_pbus_26m_sel", vlp_sspm_26m_sel_parents,
		0x050, 0x054, 0x058, 24, 1,
		0x004, 19),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG0_SEL, "vlp_camtg0_sel", vlp_camtg0_sel_parents,
		0x060, 0x064, 0x068,
		0x12614, 0x2003c, 0x20040,
		0, 4, 7, 0x004, 20, 0x270, 11),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG1_SEL, "vlp_camtg1_sel", vlp_camtg0_sel_parents,
		0x060, 0x064, 0x068,
		0x12614, 0x2003c, 0x20040,
		8, 4, 15, 0x004, 21, 0x270, 10),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG2_SEL, "vlp_camtg2_sel", vlp_camtg2_sel_parents,
		0x060, 0x064, 0x068,
		0x12614, 0x2003c, 0x20040,
		16, 4, 23, 0x004, 22, 0x270, 9),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG3_SEL, "vlp_camtg3_sel", vlp_camtg2_sel_parents,
		0x060, 0x064, 0x068,
		0x12614, 0x2003c, 0x20040,
		24, 4, 31, 0x004, 23, 0x270, 8),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG4_SEL, "vlp_camtg4_sel", vlp_camtg2_sel_parents,
		0x070, 0x074, 0x078,
		0x12618, 0x20048, 0x2004c,
		0, 4, 7, 0x004, 24, 0x270, 7),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG5_SEL, "vlp_camtg5_sel", vlp_camtg2_sel_parents,
		0x070, 0x074, 0x078,
		0x12618, 0x20048, 0x2004c,
		8, 4, 15, 0x004, 25, 0x270, 6),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG6_SEL, "vlp_camtg6_sel", vlp_camtg2_sel_parents,
		0x070, 0x074, 0x078,
		0x12618, 0x20048, 0x2004c,
		16, 4, 23, 0x004, 26, 0x270, 5),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_VLP_CAMTG7_SEL, "vlp_camtg7_sel", vlp_camtg2_sel_parents,
		0x070, 0x074, 0x078,
		0x12618, 0x20048, 0x2004c,
		24, 4, 31, 0x004, 27, 0x270, 4),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_AUD_ENGEN1_SEL, "vlp_aud_engen1_sel", vlp_aud_engen1_sel_parents,
		0x080, 0x084, 0x088, 0, 2, 7,
		0x004, 28, 0x270, 3),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_AUD_ENGEN2_SEL, "vlp_aud_engen2_sel", vlp_aud_engen2_sel_parents,
		0x080, 0x084, 0x088, 8, 2, 15,
		0x004, 29, 0x270, 2),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_AUD_SW_ENGEN1_SEL, "vlp_aud_sw_engen1_sel", vlp_aud_sw_engen1_sel_parents,
		0x080, 0x084, 0x088, 16, 2, 23,
		0x004, 30, 0x270, 1),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_AUD_SW_ENGEN2_SEL, "vlp_aud_sw_engen2_sel", vlp_aud_sw_engen2_sel_parents,
		0x080, 0x084, 0x088, 24, 2, 31,
		0x008, 0, 0x270, 0),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_AUD_INTBUS_SEL, "vlp_aud_intbus_sel", vlp_aud_intbus_sel_parents,
		0x090, 0x094, 0x098, 0, 2, 7,
		0x008, 1, 0x274, 31),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_AUDIO_H_SEL, "vlp_audio_h_sel", vlp_audio_h_sel_parents,
		0x090, 0x094, 0x098, 8, 2, 15,
		0x008, 2, 0x274, 30),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_USB_SEL, "vlp_usb_sel", vlp_usb_sel_parents,
		0x090, 0x094, 0x098, 16, 2, 23,
		0x008, 3, 0x274, 29),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_USB_XHCI_SEL, "vlp_usb_xhci_sel", vlp_usb_sel_parents,
		0x090, 0x094, 0x098, 24, 2, 31,
		0x008, 4, 0x274, 28),
	MUX_CLR_SET_UPD(CLK_VLP_SPU0_VLP_SEL, "vlp_spu0_vlp_sel", vlp_spu0_vlp_sel_parents,
		0x0a0, 0x0a4, 0x0a8, 8, 3,
		0x008, 6),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_SCP_SEL, "vlp_scp_sel", vlp_scp_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 0, 2, 7,
		0x008, 9, 0x274, 23),
	MUX_CLR_SET_UPD(CLK_VLP_SCP_SPI_SEL, "vlp_scp_spi_sel", vlp_scp_spi_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 8, 2,
		0x008, 10),
	MUX_CLR_SET_UPD(CLK_VLP_SCP_IIC_SEL, "vlp_scp_iic_sel", vlp_scp_iic_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 16, 2,
		0x008, 11),
	MUX_CLR_SET_UPD(CLK_VLP_SCP_IIC_HS_SEL, "vlp_scp_iic_hs_sel", vlp_scp_iic_hs_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 24, 2,
		0x008, 12),
	MUX_CLR_SET_UPD(CLK_VLP_USB_MEM_VLP_SEL, "vlp_usb_mem_vlp_sel", vlp_usb_mem_vlp_sel_parents,
		0x0c0, 0x0c4, 0x0c8, 8, 1,
		0x008, 14),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_VLP_DISP_PWM_SEL, "vlp_disp_pwm_sel", vlp_disp_pwm_sel_parents,
		0x0c0, 0x0c4, 0x0c8, 16, 3, 23,
		0x008, 15, 0x274, 17),
	MUX_CLR_SET_UPD(CLK_VLP_PWRAP_ULPOSC_SEL, "vlp_pwrap_ulposc_sel", vlp_pwrap_ulposc_sel_parents,
		0x0d0, 0x0d4, 0x0d8, 0, 2,
		0x008, 17),
	MUX_CLR_SET_UPD(CLK_VLP_TIA_SEL, "vlp_tia_sel", vlp_pwrap_ulposc_sel_parents,
		0x0d0, 0x0d4, 0x0d8, 8, 2,
		0x008, 18),
	MUX_CLR_SET_UPD(CLK_VLP_SPMI_M_SEL, "vlp_spmi_m_sel", vlp_spmi_m_sel_parents,
		0x0d0, 0x0d4, 0x0d8, 16, 2,
		0x008, 19),
	MUX_CLR_SET_UPD(CLK_VLP_HVS_SEL, "vlp_hvs_sel", vlp_sspm_26m_sel_parents,
		0x0d0, 0x0d4, 0x0d8, 24, 1,
		0x008, 20),
};

static const struct mtk_clk_desc vlp_ck_desc = {
	.factor_clks = vlp_divs,
	.num_factor_clks = ARRAY_SIZE(vlp_divs),
	.mux_clks = vlp_muxes,
	.num_mux_clks = ARRAY_SIZE(vlp_muxes),
	.clk_lock = &mt6993_clk_lock,
};

static const struct of_device_id of_match_clk_mt6993_vlp[] = {
	{ .compatible = "mediatek,mt6993-cksys_vlp", .data = &vlp_ck_desc },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6993_vlp);

static struct platform_driver clk_mt6993_vlp_drv = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6993-vlpckgen",
		.of_match_table = of_match_clk_mt6993_vlp,
	},
};
static int __init clk_mt6993_vlp_init(void)
{
	return platform_driver_register(&clk_mt6993_vlp_drv);
}
subsys_initcall(clk_mt6993_vlp_init);

MODULE_DESCRIPTION("MediaTek MT6993 VLP clock generator driver");
MODULE_LICENSE("GPL");
