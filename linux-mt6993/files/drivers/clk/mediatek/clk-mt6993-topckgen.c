// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2025 MediaTek Inc.
 */

#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>

#include "clk-mtk.h"
#include "clk-mux.h"

static DEFINE_SPINLOCK(mt6993_clk_lock);

static const struct mtk_fixed_factor top_divs[] = {
	FACTOR(CLK_TOP_CLKRTC, "cksys_clkrtc", "clk32k", 1, 1),
	FACTOR(CLK_TOP_TCK_26M_MX9_CK, "cksys_tck_26m_mx9_ck", "clk26m", 1, 1),
	FACTOR(CLK_TOP_MAINPLL_D2, "cksys_mainpll_d2", "mainpll", 1, 2),
	FACTOR(CLK_TOP_MAINPLL_D3, "cksys_mainpll_d3", "mainpll", 1, 3),
	FACTOR(CLK_TOP_MAINPLL_D4, "cksys_mainpll_d4", "mainpll", 1, 4),
	FACTOR(CLK_TOP_MAINPLL_D4_D2, "cksys_mainpll_d4_d2", "mainpll", 1, 8),
	FACTOR(CLK_TOP_MAINPLL_D4_D4, "cksys_mainpll_d4_d4", "mainpll", 1, 16),
	FACTOR(CLK_TOP_MAINPLL_D4_D8, "cksys_mainpll_d4_d8", "mainpll", 1, 32),
	FACTOR(CLK_TOP_MAINPLL_D5, "cksys_mainpll_d5", "mainpll", 1, 5),
	FACTOR(CLK_TOP_MAINPLL_D5_D2, "cksys_mainpll_d5_d2", "mainpll", 1, 10),
	FACTOR(CLK_TOP_MAINPLL_D5_D4, "cksys_mainpll_d5_d4", "mainpll", 1, 20),
	FACTOR(CLK_TOP_MAINPLL_D5_D8, "cksys_mainpll_d5_d8", "mainpll", 1, 40),
	FACTOR(CLK_TOP_MAINPLL_D6, "cksys_mainpll_d6", "mainpll", 1, 6),
	FACTOR(CLK_TOP_MAINPLL_D6_D2, "cksys_mainpll_d6_d2", "mainpll", 1, 12),
	FACTOR(CLK_TOP_MAINPLL_D6_D8, "cksys_mainpll_d6_d8", "mainpll", 1, 48),
	FACTOR(CLK_TOP_MAINPLL_D7, "cksys_mainpll_d7", "mainpll", 1, 7),
	FACTOR(CLK_TOP_MAINPLL_D7_D2, "cksys_mainpll_d7_d2", "mainpll", 1, 14),
	FACTOR(CLK_TOP_MAINPLL_D7_D4, "cksys_mainpll_d7_d4", "mainpll", 1, 28),
	FACTOR(CLK_TOP_MAINPLL_D9, "cksys_mainpll_d9", "mainpll", 1, 9),
	FACTOR(CLK_TOP_UNIVPLL_D2, "cksys_univpll_d2", "univpll", 1, 2),
	FACTOR(CLK_TOP_UNIVPLL_D3, "cksys_univpll_d3", "univpll", 1, 3),
	FACTOR(CLK_TOP_UNIVPLL_D4, "cksys_univpll_d4", "univpll", 1, 4),
	FACTOR(CLK_TOP_UNIVPLL_D4_D2, "cksys_univpll_d4_d2", "univpll", 1, 8),
	FACTOR(CLK_TOP_UNIVPLL_D4_D4, "cksys_univpll_d4_d4", "univpll", 1, 16),
	FACTOR(CLK_TOP_UNIVPLL_D4_D8, "cksys_univpll_d4_d8", "univpll", 1, 32),
	FACTOR(CLK_TOP_UNIVPLL_D5, "cksys_univpll_d5", "univpll", 1, 5),
	FACTOR(CLK_TOP_UNIVPLL_D5_D2, "cksys_univpll_d5_d2", "univpll", 1, 10),
	FACTOR(CLK_TOP_UNIVPLL_D5_D4, "cksys_univpll_d5_d4", "univpll", 1, 20),
	FACTOR(CLK_TOP_UNIVPLL_D6, "cksys_univpll_d6", "univpll", 1, 6),
	FACTOR(CLK_TOP_UNIVPLL_D6_D2, "cksys_univpll_d6_d2", "univpll", 1, 12),
	FACTOR(CLK_TOP_UNIVPLL_D6_D4, "cksys_univpll_d6_d4", "univpll", 1, 24),
	FACTOR(CLK_TOP_UNIVPLL_D6_D8, "cksys_univpll_d6_d8", "univpll", 1, 48),
	FACTOR(CLK_TOP_UNIVPLL_D6_D16, "cksys_univpll_d6_d16", "univpll", 1, 96),
	FACTOR(CLK_TOP_UNIVPLL_192M, "cksys_univpll_192m", "univpll", 1, 13),
	FACTOR(CLK_TOP_UNIVPLL_192M_D8, "cksys_univpll_192m_d8", "univpll", 1, 104),
	FACTOR(CLK_TOP_UNIVPLL_192M_D16, "cksys_univpll_192m_d16", "univpll", 1, 208),
	FACTOR(CLK_TOP_UNIVPLL_192M_D32, "cksys_univpll_192m_d32", "univpll", 1, 416),
	FACTOR(CLK_TOP_UNIVPLL_192M_D10, "cksys_univpll_192m_d10", "univpll", 1, 130),
	FACTOR(CLK_TOP_MSDCPLL_CK, "cksys_msdcpll_ck", "msdcpll", 1, 1),
	FACTOR(CLK_TOP_MSDCPLL_D2, "cksys_msdcpll_d2", "msdcpll", 1, 2),
	FACTOR(CLK_TOP_APLL1_CK, "cksys_apll1_ck", "apll1", 1, 1),
	FACTOR(CLK_TOP_APLL1_D4, "cksys_apll1_d4", "apll1", 1, 4),
	FACTOR(CLK_TOP_APLL1_D8, "cksys_apll1_d8", "apll1", 1, 8),
	FACTOR(CLK_TOP_APLL2_CK, "cksys_apll2_ck", "apll2", 1, 1),
	FACTOR(CLK_TOP_APLL2_D4, "cksys_apll2_d4", "apll2", 1, 4),
	FACTOR(CLK_TOP_APLL2_D8, "cksys_apll2_d8", "apll2", 1, 8),
	FACTOR(CLK_TOP_OSC, "cksys_osc", "ulposc", 1, 1),
	FACTOR(CLK_TOP_OSC_D2, "cksys_osc_d2", "ulposc", 1, 2),
	FACTOR(CLK_TOP_OSC_D3, "cksys_osc_d3", "ulposc", 1, 3),
	FACTOR(CLK_TOP_OSC_D4, "cksys_osc_d4", "ulposc", 1, 4),
	FACTOR(CLK_TOP_OSC_D5, "cksys_osc_d5", "ulposc", 1, 5),
	FACTOR(CLK_TOP_OSC_D7, "cksys_osc_d7", "ulposc", 1, 7),
	FACTOR(CLK_TOP_OSC_D8, "cksys_osc_d8", "ulposc", 1, 8),
	FACTOR(CLK_TOP_OSC_D10, "cksys_osc_d10", "ulposc", 1, 10),
	FACTOR(CLK_TOP_OSC_D20, "cksys_osc_d20", "ulposc", 1, 20),
	FACTOR(CLK_TOP_OSC_D32, "cksys_osc_d32", "ulposc", 1, 32),
	FACTOR(CLK_TOP_OSC_D40, "cksys_osc_d40", "ulposc", 1, 40),
	FACTOR(CLK_TOP_MMPLL_D2, "cksys_mmpll_d2", "mmpll", 1, 2),
	FACTOR(CLK_TOP_EMIPLL_D2, "cksys_emipll_d2", "emipll", 1, 2),
	FACTOR(CLK_TOP_EMIPLL_D3, "cksys_emipll_d3", "emipll", 1, 3),
	FACTOR(CLK_TOP_F26M_CK, "cksys_f26m_ck", "clk26m", 1, 1),
	FACTOR(CLK_TOP_RTC_CK, "cksys_rtc_ck", "clk32k", 1, 1),
	FACTOR(CLK_TOP_PERI_AXI_CK, "cksys_peri_axi_ck", "cksys_peri_axi_sel", 1, 1),
	FACTOR(CLK_TOP_PERI_FMEM_SUB_CK, "cksys_peri_fmem_sub_ck", "cksys_peri_fmem_sub_sel", 1, 1),
	FACTOR(CLK_TOP_SSR_PKA_CK, "cksys_ssr_pka_ck", "cksys_ssr_pka_sel", 1, 1),
	FACTOR(CLK_TOP_SSR_DMA_CK, "cksys_ssr_dma_ck", "cksys_ssr_dma_sel", 1, 1),
	FACTOR(CLK_TOP_SSR_KDF_CK, "cksys_ssr_kdf_ck", "cksys_ssr_kdf_sel", 1, 1),
	FACTOR(CLK_TOP_SSR_RNG_CK, "cksys_ssr_rng_ck", "cksys_ssr_rng_sel", 1, 1),
	FACTOR(CLK_TOP_AUD_1_CK, "cksys_aud_1_ck", "cksys_aud_1_sel", 1, 1),
	FACTOR(CLK_TOP_AUD_2_CK, "cksys_aud_2_ck", "cksys_aud_2_sel", 1, 1),
	FACTOR(CLK_TOP_DPMAIF_MAIN_CK, "cksys_dpmaif_main_ck", "cksys_dpmaif_main_sel", 1, 1),
	FACTOR(CLK_TOP_SPI0_B_CK, "cksys_spi0_b_ck", "cksys_spi0_b_sel", 1, 1),
	FACTOR(CLK_TOP_SPI1_B_CK, "cksys_spi1_b_ck", "cksys_spi1_b_sel", 1, 1),
	FACTOR(CLK_TOP_SPI2_B_CK, "cksys_spi2_b_ck", "cksys_spi2_b_sel", 1, 1),
	FACTOR(CLK_TOP_SPI3_B_CK, "cksys_spi3_b_ck", "cksys_spi3_b_sel", 1, 1),
	FACTOR(CLK_TOP_SPI4_B_CK, "cksys_spi4_b_ck", "cksys_spi4_b_sel", 1, 1),
	FACTOR(CLK_TOP_SPI5_B_CK, "cksys_spi5_b_ck", "cksys_spi5_b_sel", 1, 1),
	FACTOR(CLK_TOP_SPI6_B_CK, "cksys_spi6_b_ck", "cksys_spi6_b_sel", 1, 1),
	FACTOR(CLK_TOP_SPI7_B_CK, "cksys_spi7_b_ck", "cksys_spi7_b_sel", 1, 1),
	FACTOR(CLK_TOP_TL_CK, "cksys_tl_ck", "cksys_tl_sel", 1, 1),
	FACTOR(CLK_TOP_TL_P1_CK, "cksys_tl_p1_ck", "cksys_tl_p1_sel", 1, 1),
	FACTOR(CLK_TOP_AES_UFSFDE_0_CK, "cksys_aes_ufsfde_0_ck", "cksys_aes_ufsfde_0_sel", 1, 1),
	FACTOR(CLK_TOP_U_0_CK, "cksys_u_0_ck", "cksys_u_0_sel", 1, 1),
	FACTOR(CLK_TOP_AES_UFSFDE_1_CK, "cksys_aes_ufsfde_1_ck", "cksys_aes_ufsfde_1_sel", 1, 1),
	FACTOR(CLK_TOP_U_1_CK, "cksys_u_1_ck", "cksys_u_1_sel", 1, 1),
	FACTOR(CLK_TOP_UART_CK, "cksys_uart_ck", "cksys_uart_sel", 1, 1),
	FACTOR(CLK_TOP_I2C_PERI_CK, "cksys_i2c_peri_ck", "cksys_i2c_peri_sel", 1, 1),
	FACTOR(CLK_TOP_I2C_NORTH_CK, "cksys_i2c_north_ck", "cksys_i2c_north_sel", 1, 1),
	FACTOR(CLK_TOP_I2C_EAST_CK, "cksys_i2c_east_ck", "cksys_i2c_east_sel", 1, 1),
	FACTOR(CLK_TOP_I2C_WEST_CK, "cksys_i2c_west_ck", "cksys_i2c_west_sel", 1, 1),
	FACTOR(CLK_TOP_MSDC30_1_CK, "cksys_msdc30_1_ck", "cksys_msdc30_1_sel", 1, 1),
	FACTOR(CLK_TOP_MSDC30_2_CK, "cksys_msdc30_2_ck", "cksys_msdc30_2_sel", 1, 1),
	FACTOR(CLK_TOP_AOV_26M_CK, "cksys_aov_26m_ck", "cksys_aov_26m_sel", 1, 1),
	FACTOR(CLK_TOP_PERI_AXI_PERI_CK, "cksys_peri_axi_peri_ck", "cksys_peri_axi_ck", 1, 1),
	FACTOR(CLK_TOP_PERI_AXI_UFS0_CK, "cksys_peri_axi_ufs0_ck", "cksys_peri_axi_ck", 1, 1),
	FACTOR(CLK_TOP_PERI_AXI_UFS1_CK, "cksys_peri_axi_ufs1_ck", "cksys_peri_axi_ck", 1, 1),
	FACTOR(CLK_TOP_PERI_AXI_PEXTP0_CK, "cksys_peri_axi_pextp0_ck", "cksys_peri_axi_ck", 1, 1),
	FACTOR(CLK_TOP_PERI_AXI_PEXTP1_CK, "cksys_peri_axi_pextp1_ck", "cksys_peri_axi_ck", 1, 1),
	FACTOR(CLK_TOP_PERI_M_PEXTP0_CK, "cksys_peri_m_pextp0_ck", "cksys_peri_fmem_sub_ck", 1, 1),
	FACTOR(CLK_TOP_MSDC30_1_SRC_CK, "cksys_msdc30_1_src_ck", "cksys_msdc30_1_ck", 1, 1),
	FACTOR(CLK_TOP_MSDC30_1_H_CK, "cksys_msdc30_1_h_ck", "cksys_msdc30_1_ck", 1, 1),
	FACTOR(CLK_TOP_MSDC30_2_SRC_CK, "cksys_msdc30_2_src_ck", "cksys_msdc30_2_ck", 1, 1),
	FACTOR(CLK_TOP_MSDC30_2_H_CK, "cksys_msdc30_2_h_ck", "cksys_msdc30_2_ck", 1, 1),
	FACTOR(CLK_TOP_IMG_AOV_26M_CK, "cksys_img_aov_26m_ck", "cksys_aov_26m_ck", 1, 1),
	FACTOR(CLK_TOP_CAM_AOV_26M_CK, "cksys_cam_aov_26m_ck", "cksys_aov_26m_ck", 1, 1),
	FACTOR(CLK_TOP_MFG_EB, "mfg_eb", "cksys_f26m_ck", 1, 1),
};

static const char * const cksys_axi_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_osc_d4",
	"cksys_mainpll_d7_d2",
};

static const char * const cksys_peri_axi_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d8",
	"cksys_mainpll_d5_d4",
	"cksys_mainpll_d7_d2",
};

static const char * const cksys_ch_infra_axi_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d7_d2",
};

static const char * const cksys_ch_infra_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d7_d2",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d7",
	"cksys_mainpll_d5",
	"cksys_mainpll_d4",
	"cksys_univpll_d4",
	"cksys_mainpll_d3",
	"cksys_univpll_d3",
	"cksys_mainpll_d2",
	"cksys_univpll_d2",
	"cksys_emipll_d2",
	"cksys_mmpll_d2",
};

static const char * const cksys_mem_sub_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_osc_d4",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d6",
	"cksys_mainpll_d5",
	"cksys_mainpll_d4",
	"cksys_mainpll_d3",
};

static const char * const cksys_peri_fmem_sub_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d5_d4",
	"cksys_osc_d4",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d6",
	"cksys_mainpll_d5",
	"cksys_mainpll_d4",
};

static const char * const cksys_io_noc_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_osc_d4",
	"cksys_mainpll_d9",
};

static const char * const cksys_hash_noc_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_osc_d4",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d5",
	"cksys_mainpll_d4",
	"cksys_mainpll_d3",
	"cksys_mainpll_d2",
	"cksys_univpll_d2",
};

static const char * const cksys_peri_noc_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d4",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d6",
	"cksys_mainpll_d5",
	"cksys_mainpll_d4",
	"cksys_mainpll_d3",
};

static const char * const cksys_md_emi_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4",
};

static const char * const cksys_emi_n_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d4",
	"cksys_mainpll_d6_d2",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d7",
	"cksys_mainpll_d5",
	"cksys_mainpll_d4",
	"cksys_mainpll_d3",
	"cksys_emipll_d3",
	"cksys_mainpll_d9",
};

static const char * const cksys_emi_infra_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d4",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d7",
	"cksys_mainpll_d5",
	"cksys_mainpll_d3",
	"cksys_mainpll_d2",
	"cksys_emipll_d2",
};

static const char * const cksys_emi_infra_sspm_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d6_d2",
	"cksys_mainpll_d5_d2",
	"cksys_osc_d2",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d6",
};

static const char * const cksys_osc_emi_ifr_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d2",
	"cksys_mainpll_d4_d2",
};

static const char * const cksys_emi_infra_26m_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
};

static const char * const cksys_cbus_phy_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d6_d8",
	"cksys_mainpll_d5_d8",
	"cksys_mainpll_d7_d2",
	"cksys_mainpll_d5_d2",
};

static const char * const cksys_atb_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d6",
	"cksys_mainpll_d4",
};

static const char * const cksys_cirq_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d7_d4",
};

static const char * const cksys_mcu_infra_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d20",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d9",
};

static const char * const cksys_apu_ext_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d5",
	"cksys_osc_d4",
	"cksys_osc_d3",
	"cksys_mainpll_d7_d2",
	"cksys_univpll_d5_d2",
};

static const char * const cksys_ssr_pka_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d7",
	"cksys_mainpll_d6",
	"cksys_mainpll_d5",
};

static const char * const cksys_ssr_kdf_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d7",
};

static const char * const cksys_ssr_rng_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d5_d2",
	"cksys_mainpll_d4_d2",
};

static const char * const cksys_adsp_uarthub_b_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_univpll_d6_d4",
	"cksys_univpll_d6_d2",
};

static const char * const cksys_aud_1_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_apll1_ck",
};

static const char * const cksys_aud_2_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_apll2_ck",
};

static const char * const cksys_dpmaif_main_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_univpll_d4_d4",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d6",
	"cksys_mainpll_d5",
	"cksys_univpll_d5",
	"cksys_mainpll_d4",
};

static const char * const cksys_ipseast_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d5",
	"cksys_osc_d2",
	"cksys_mainpll_d4",
	"cksys_mainpll_d3",
	"cksys_mainpll_d2",
};

static const char * const cksys_smapck_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d8",
};

static const char * const cksys_ipic_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d7_d2",
	"cksys_osc_d3",
};

static const char * const cksys_spi0_b_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_univpll_d6_d4",
	"cksys_univpll_d5_d4",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d7_d2",
	"cksys_mainpll_d6_d2",
	"cksys_univpll_192m",
	"cksys_univpll_d6_d2",
};

static const char * const cksys_tl_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d7_d4",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d5_d2",
};

static const char * const cksys_tl_p1_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d5_d2",
};

static const char * const cksys_pwm_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d7_d4",
	"cksys_univpll_d4_d8",
};

static const char * const cksys_aes_ufsfde_0_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d2",
	"cksys_univpll_d6",
	"cksys_mainpll_d4",
};

static const char * const cksys_u_0_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d4",
	"cksys_mainpll_d4_d2",
	"cksys_mainpll_d5",
	"cksys_univpll_d5",
};

static const char * const cksys_uart_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_univpll_d6_d8",
	"cksys_univpll_d6_d4",
	"cksys_univpll_d6_d2",
};

static const char * const cksys_i2c_peri_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_univpll_d5_d4",
	"cksys_mainpll_d4_d4",
	"cksys_univpll_d5_d2",
};

static const char * const cksys_msdc_macro_1p_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d4_d4",
	"cksys_msdcpll_d2",
	"cksys_msdcpll_ck",
};

static const char * const cksys_msdc30_1_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d6_d2",
	"cksys_msdcpll_d2",
};

static const char * const cksys_gridsensor_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_mainpll_d5_d4",
};

static const char * const cksys_emi_wdat_sel_parents[] = {
	"cksys_tck_26m_mx9_ck",
	"cksys_osc_d4",
	"cksys_mainpll_d4_d2",
	"cksys_univpll_d6",
	"cksys_mainpll_d5",
	"cksys_mainpll_d4",
	"cksys_univpll_d3",
	"cksys_mainpll_d2",
	"cksys_univpll_d2",
	"cksys_mmpll_d2",
};

static const char * const cksys_apll_i2sin0_m_sel_parents[] = {
	"cksys_aud_1_sel",
	"cksys_aud_2_sel",
};
static const struct mtk_mux top_muxes[] = {
	MUX_CLR_SET_UPD(CLK_TOP_AXI_SEL, "cksys_axi_sel", cksys_axi_sel_parents,
		0x010, 0x014, 0x018, 0, 2,
		0x004, 0),
	MUX_CLR_SET_UPD(CLK_TOP_PERI_AXI_SEL, "cksys_peri_axi_sel", cksys_peri_axi_sel_parents,
		0x010, 0x014, 0x018, 8, 2,
		0x004, 1),
	MUX_CLR_SET_UPD(CLK_TOP_CH_INFRA_AXI_SEL, "cksys_ch_infra_axi_sel", cksys_ch_infra_axi_sel_parents,
		0x010, 0x014, 0x018, 16, 2,
		0x004, 2),
	MUX_CLR_SET_UPD(CLK_TOP_CH_INFRA_SEL, "cksys_ch_infra_sel", cksys_ch_infra_sel_parents,
		0x010, 0x014, 0x018, 24, 4,
		0x004, 3),
	MUX_CLR_SET_UPD(CLK_TOP_MEM_SUB_SEL, "cksys_mem_sub_sel", cksys_mem_sub_sel_parents,
		0x020, 0x024, 0x028, 0, 3,
		0x004, 4),
	MUX_CLR_SET_UPD(CLK_TOP_HASH_SUB_SEL, "cksys_hash_sub_sel", cksys_mem_sub_sel_parents,
		0x020, 0x024, 0x028, 8, 3,
		0x004, 5),
	MUX_CLR_SET_UPD(CLK_TOP_PERI_FMEM_SUB_SEL, "cksys_peri_fmem_sub_sel", cksys_peri_fmem_sub_sel_parents,
		0x020, 0x024, 0x028, 16, 3,
		0x004, 6),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_ZRAM_SUB_SEL, "cksys_zram_sub_sel", cksys_mem_sub_sel_parents,
		0x020, 0x024, 0x028, 24, 3, 31,
		0x004, 7, 0x270, 24),
	MUX_CLR_SET_UPD(CLK_TOP_IO_NOC_SEL, "cksys_io_noc_sel", cksys_io_noc_sel_parents,
		0x030, 0x034, 0x038, 0, 2,
		0x004, 8),
	MUX_CLR_SET_UPD(CLK_TOP_HASH_NOC_SEL, "cksys_hash_noc_sel", cksys_hash_noc_sel_parents,
		0x030, 0x034, 0x038, 8, 4,
		0x004, 9),
	MUX_CLR_SET_UPD(CLK_TOP_PERI_NOC_SEL, "cksys_peri_noc_sel", cksys_peri_noc_sel_parents,
		0x030, 0x034, 0x038, 16, 3,
		0x004, 10),
	MUX_CLR_SET_UPD(CLK_TOP_MD_EMI_SEL, "cksys_md_emi_sel", cksys_md_emi_sel_parents,
		0x030, 0x034, 0x038, 24, 1,
		0x004, 11),
	MUX_CLR_SET_UPD(CLK_TOP_EMI_N_SEL, "cksys_emi_n_sel", cksys_emi_n_sel_parents,
		0x040, 0x044, 0x048, 0, 4,
		0x004, 12),
	MUX_CLR_SET_UPD(CLK_TOP_EMI_S_SEL, "cksys_emi_s_sel", cksys_emi_n_sel_parents,
		0x040, 0x044, 0x048, 8, 4,
		0x004, 13),
	MUX_CLR_SET_UPD(CLK_TOP_EMI_INFRA_SEL, "cksys_emi_infra_sel", cksys_emi_infra_sel_parents,
		0x040, 0x044, 0x048, 16, 3,
		0x004, 14),
	MUX_CLR_SET_UPD(CLK_TOP_EMI_INFRA_SSPM_SEL, "cksys_emi_infra_sspm_sel", cksys_emi_infra_sspm_sel_parents,
		0x040, 0x044, 0x048, 24, 3,
		0x004, 15),
	MUX_CLR_SET_UPD(CLK_TOP_OSC_EMI_IFR_SEL, "cksys_osc_emi_ifr_sel", cksys_osc_emi_ifr_sel_parents,
		0x050, 0x054, 0x058, 0, 2,
		0x004, 16),
	MUX_CLR_SET_UPD(CLK_TOP_EMI_INFRA_26M_SEL, "cksys_emi_infra_26m_sel", cksys_emi_infra_26m_sel_parents,
		0x050, 0x054, 0x058, 8, 1,
		0x004, 17),
	MUX_CLR_SET_UPD(CLK_TOP_INFRA_26M_SEL, "cksys_infra_26m_sel", cksys_emi_infra_26m_sel_parents,
		0x050, 0x054, 0x058, 16, 1,
		0x004, 18),
	MUX_CLR_SET_UPD(CLK_TOP_CBUS_PHY_SEL, "cksys_cbus_phy_sel", cksys_cbus_phy_sel_parents,
		0x050, 0x054, 0x058, 24, 3,
		0x004, 19),
	MUX_CLR_SET_UPD(CLK_TOP_ATB_SEL, "cksys_atb_sel", cksys_atb_sel_parents,
		0x060, 0x064, 0x068, 0, 3,
		0x004, 20),
	MUX_CLR_SET_UPD(CLK_TOP_CIRQ_SEL, "cksys_cirq_sel", cksys_cirq_sel_parents,
		0x060, 0x064, 0x068, 8, 2,
		0x004, 21),
	MUX_CLR_SET_UPD(CLK_TOP_MCU_INFRA_SEL, "cksys_mcu_infra_sel", cksys_mcu_infra_sel_parents,
		0x060, 0x064, 0x068, 16, 2,
		0x004, 22),
	MUX_CLR_SET_UPD(CLK_TOP_APU_EXT_SEL, "cksys_apu_ext_sel", cksys_apu_ext_sel_parents,
		0x070, 0x074, 0x078, 16, 3,
		0x004, 26),
	MUX_CLR_SET_UPD(CLK_TOP_SSR_PKA_SEL, "cksys_ssr_pka_sel", cksys_ssr_pka_sel_parents,
		0x080, 0x084, 0x088, 0, 3,
		0x004, 28),
	MUX_CLR_SET_UPD(CLK_TOP_SSR_DMA_SEL, "cksys_ssr_dma_sel", cksys_ssr_pka_sel_parents,
		0x080, 0x084, 0x088, 8, 3,
		0x004, 29),
	MUX_CLR_SET_UPD(CLK_TOP_SSR_KDF_SEL, "cksys_ssr_kdf_sel", cksys_ssr_kdf_sel_parents,
		0x080, 0x084, 0x088, 16, 2,
		0x004, 30),
	MUX_CLR_SET_UPD(CLK_TOP_SSR_RNG_SEL, "cksys_ssr_rng_sel", cksys_ssr_rng_sel_parents,
		0x080, 0x084, 0x088, 24, 2,
		0x008, 0),
	MUX_CLR_SET_UPD(CLK_TOP_EFUSE_SEL, "cksys_efuse_sel", cksys_emi_infra_26m_sel_parents,
		0x090, 0x094, 0x098, 8, 1,
		0x008, 2),
	MUX_CLR_SET_UPD(CLK_TOP_DPSW_CMP_26M_SEL, "cksys_dpsw_cmp_26m_sel", cksys_emi_infra_26m_sel_parents,
		0x090, 0x094, 0x098, 24, 1,
		0x008, 4),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_ADSP_UARTHUB_B_SEL, "cksys_adsp_uarthub_b_sel", cksys_adsp_uarthub_b_sel_parents,
		0x0a0, 0x0a4, 0x0a8,
		0x12600, 0x20000, 0x20004,
		0, 2, 7, 0x008, 5, 0x274, 27),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_AUD_1_SEL, "cksys_aud_1_sel", cksys_aud_1_sel_parents,
		0x0a0, 0x0a4, 0x0a8, 8, 1, 15,
		0x008, 6, 0x274, 26),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_AUD_2_SEL, "cksys_aud_2_sel", cksys_aud_2_sel_parents,
		0x0a0, 0x0a4, 0x0a8, 16, 1, 23,
		0x008, 7, 0x274, 25),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_DPMAIF_MAIN_SEL, "cksys_dpmaif_main_sel", cksys_dpmaif_main_sel_parents,
		0x0a0, 0x0a4, 0x0a8, 24, 3, 31,
		0x008, 8, 0x274, 24),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_IPSEAST_SEL, "cksys_ipseast_sel", cksys_ipseast_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 0, 3, 7,
		0x008, 9, 0x274, 23),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_IPSWEST_SEL, "cksys_ipswest_sel", cksys_ipseast_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 8, 3, 15,
		0x008, 10, 0x274, 22),
	MUX_CLR_SET_UPD(CLK_TOP_SMAPCK_SEL, "cksys_smapck_sel", cksys_smapck_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 16, 1,
		0x008, 11),
	MUX_CLR_SET_UPD(CLK_TOP_IPIC_SEL, "cksys_ipic_sel", cksys_ipic_sel_parents,
		0x0b0, 0x0b4, 0x0b8, 24, 2,
		0x008, 12),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI0_B_SEL, "cksys_spi0_b_sel", cksys_spi0_b_sel_parents,
		0x0c0, 0x0c4, 0x0c8,
		0x12604, 0x2000c, 0x20010,
		0, 3, 7, 0x008, 13, 0x274, 19),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI1_B_SEL, "cksys_spi1_b_sel", cksys_spi0_b_sel_parents,
		0x0c0, 0x0c4, 0x0c8,
		0x12604, 0x2000c, 0x20010,
		8, 3, 15, 0x008, 14, 0x274, 18),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI2_B_SEL, "cksys_spi2_b_sel", cksys_spi0_b_sel_parents,
		0x0c0, 0x0c4, 0x0c8,
		0x12604, 0x2000c, 0x20010,
		16, 3, 23, 0x008, 15, 0x274, 17),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI3_B_SEL, "cksys_spi3_b_sel", cksys_spi0_b_sel_parents,
		0x0c0, 0x0c4, 0x0c8,
		0x12604, 0x2000c, 0x20010,
		24, 3, 31, 0x008, 16, 0x274, 16),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI4_B_SEL, "cksys_spi4_b_sel", cksys_spi0_b_sel_parents,
		0x0d0, 0x0d4, 0x0d8,
		0x12608, 0x20018, 0x2001c,
		0, 3, 7, 0x008, 17, 0x274, 15),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI5_B_SEL, "cksys_spi5_b_sel", cksys_spi0_b_sel_parents,
		0x0d0, 0x0d4, 0x0d8,
		0x12608, 0x20018, 0x2001c,
		8, 3, 15, 0x008, 18, 0x274, 14),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI6_B_SEL, "cksys_spi6_b_sel", cksys_spi0_b_sel_parents,
		0x0d0, 0x0d4, 0x0d8,
		0x12608, 0x20018, 0x2001c,
		16, 3, 23, 0x008, 19, 0x274, 13),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_SPI7_B_SEL, "cksys_spi7_b_sel", cksys_spi0_b_sel_parents,
		0x0d0, 0x0d4, 0x0d8,
		0x12608, 0x20018, 0x2001c,
		24, 3, 31, 0x008, 20, 0x274, 12),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_TL_SEL, "cksys_tl_sel", cksys_tl_sel_parents,
		0x0e0, 0x0e4, 0x0e8, 8, 2, 15,
		0x008, 22, 0x274, 10),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_TL_P1_SEL, "cksys_tl_p1_sel", cksys_tl_p1_sel_parents,
		0x0e0, 0x0e4, 0x0e8, 16, 2, 23,
		0x008, 23, 0x274, 9),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_PWM_SEL, "cksys_pwm_sel", cksys_pwm_sel_parents,
		0x0e0, 0x0e4, 0x0e8, 24, 2, 31,
		0x008, 24, 0x274, 8),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_AES_UFSFDE_0_SEL, "cksys_aes_ufsfde_0_sel", cksys_aes_ufsfde_0_sel_parents,
		0x0f0, 0x0f4, 0x0f8, 0, 2, 7,
		0x008, 25, 0x274, 7),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_U_0_SEL, "cksys_u_0_sel", cksys_u_0_sel_parents,
		0x0f0, 0x0f4, 0x0f8, 8, 3, 15,
		0x008, 26, 0x274, 6),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_AES_UFSFDE_1_SEL, "cksys_aes_ufsfde_1_sel", cksys_aes_ufsfde_0_sel_parents,
		0x0f0, 0x0f4, 0x0f8, 24, 2, 31,
		0x008, 28, 0x274, 4),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_U_1_SEL, "cksys_u_1_sel", cksys_u_0_sel_parents,
		0x100, 0x104, 0x108, 0, 3, 7,
		0x008, 29, 0x274, 3),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_UARTHUB_B_SEL, "cksys_uarthub_b_sel", cksys_adsp_uarthub_b_sel_parents,
		0x100, 0x104, 0x108,
		0x1260c, 0x20024, 0x20028,
		16, 2, 23, 0x00c, 0, 0x274, 1),
	MUX_GATE_HWV_FENC_CLR_SET_UPD(CLK_TOP_UART_SEL, "cksys_uart_sel", cksys_uart_sel_parents,
		0x100, 0x104, 0x108,
		0x1260c, 0x20024, 0x20028,
		24, 2, 31, 0x00c, 1, 0x274, 0),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_I2C_PERI_SEL, "cksys_i2c_peri_sel", cksys_i2c_peri_sel_parents,
		0x110, 0x114, 0x118, 0, 2, 7,
		0x00c, 2, 0x278, 31),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_I2C_NORTH_SEL, "cksys_i2c_north_sel", cksys_i2c_peri_sel_parents,
		0x110, 0x114, 0x118, 8, 2, 15,
		0x00c, 3, 0x278, 30),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_I2C_EAST_SEL, "cksys_i2c_east_sel", cksys_i2c_peri_sel_parents,
		0x110, 0x114, 0x118, 16, 2, 23,
		0x00c, 4, 0x278, 29),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_I2C_WEST_SEL, "cksys_i2c_west_sel", cksys_i2c_peri_sel_parents,
		0x110, 0x114, 0x118, 24, 2, 31,
		0x00c, 5, 0x278, 28),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_MSDC_MACRO_1P_SEL, "cksys_msdc_macro_1p_sel", cksys_msdc_macro_1p_sel_parents,
		0x120, 0x124, 0x128, 0, 2, 7,
		0x00c, 6, 0x278, 27),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_MSDC_MACRO_2P_SEL, "cksys_msdc_macro_2p_sel", cksys_msdc_macro_1p_sel_parents,
		0x120, 0x124, 0x128, 8, 2, 15,
		0x00c, 7, 0x278, 26),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_MSDC30_1_SEL, "cksys_msdc30_1_sel", cksys_msdc30_1_sel_parents,
		0x120, 0x124, 0x128, 16, 2, 23,
		0x00c, 8, 0x278, 25),
	MUX_GATE_FENC_CLR_SET_UPD(CLK_TOP_MSDC30_2_SEL, "cksys_msdc30_2_sel", cksys_msdc30_1_sel_parents,
		0x120, 0x124, 0x128, 24, 2, 31,
		0x00c, 9, 0x278, 24),
	MUX_CLR_SET_UPD(CLK_TOP_GRIDSENSOR_SEL, "cksys_gridsensor_sel", cksys_gridsensor_sel_parents,
		0x150, 0x154, 0x158, 8, 1,
		0x00c, 19),
	MUX_CLR_SET_UPD(CLK_TOP_AOV_26M_SEL, "cksys_aov_26m_sel", cksys_emi_infra_26m_sel_parents,
		0x150, 0x154, 0x158, 16, 1,
		0x00c, 20),
	MUX_CLR_SET_UPD(CLK_TOP_EMI_WDAT_SEL, "cksys_emi_wdat_sel", cksys_emi_wdat_sel_parents,
		0x150, 0x154, 0x158, 24, 4,
		0x00c, 21),
};

static const struct mtk_composite top_aud_divs[] = {
	MUX_FLAGS(CLK_TOP_APLL_I2SIN0_M_SEL, "cksys_apll_i2sin0_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 16, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SIN1_M_SEL, "cksys_apll_i2sin1_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 17, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SIN2_M_SEL, "cksys_apll_i2sin2_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 18, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SIN3_M_SEL, "cksys_apll_i2sin3_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 19, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SIN4_M_SEL, "cksys_apll_i2sin4_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 20, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SIN6_M_SEL, "cksys_apll_i2sin6_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 21, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SOUT0_M_SEL, "cksys_apll_i2sout0_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 22, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SOUT1_M_SEL, "cksys_apll_i2sout1_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 23, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SOUT2_M_SEL, "cksys_apll_i2sout2_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 24, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SOUT3_M_SEL, "cksys_apll_i2sout3_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 25, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SOUT4_M_SEL, "cksys_apll_i2sout4_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 26, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_I2SOUT6_M_SEL, "cksys_apll_i2sout6_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 27, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_FMI2S_M_SEL, "cksys_apll_fmi2s_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 28, 1, CLK_SET_RATE_PARENT),
	MUX_FLAGS(CLK_TOP_APLL_TDMOUT_M_SEL, "cksys_apll_tdmout_m_sel", cksys_apll_i2sin0_m_sel_parents,
		0x800, 29, 1, CLK_SET_RATE_PARENT),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SIN0, "cksys_apll12_div_i2sin0", "cksys_apll_i2sin0_m_sel",
		0x800, 0, 0x808, 8, 0),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SIN1, "cksys_apll12_div_i2sin1", "cksys_apll_i2sin1_m_sel",
		0x800, 1, 0x808, 8, 8),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SIN2, "cksys_apll12_div_i2sin2", "cksys_apll_i2sin2_m_sel",
		0x800, 2, 0x808, 8, 16),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SIN3, "cksys_apll12_div_i2sin3", "cksys_apll_i2sin3_m_sel",
		0x800, 3, 0x808, 8, 24),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SIN4, "cksys_apll12_div_i2sin4", "cksys_apll_i2sin4_m_sel",
		0x800, 4, 0x80c, 8, 0),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SIN6, "cksys_apll12_div_i2sin6", "cksys_apll_i2sin6_m_sel",
		0x800, 5, 0x80c, 8, 8),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SOUT0, "cksys_apll12_div_i2sout0", "cksys_apll_i2sout0_m_sel",
		0x800, 6, 0x80c, 8, 16),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SOUT1, "cksys_apll12_div_i2sout1", "cksys_apll_i2sout1_m_sel",
		0x800, 7, 0x80c, 8, 24),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SOUT2, "cksys_apll12_div_i2sout2", "cksys_apll_i2sout2_m_sel",
		0x800, 8, 0x810, 8, 0),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SOUT3, "cksys_apll12_div_i2sout3", "cksys_apll_i2sout3_m_sel",
		0x800, 9, 0x810, 8, 8),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SOUT4, "cksys_apll12_div_i2sout4", "cksys_apll_i2sout4_m_sel",
		0x800, 10, 0x810, 8, 16),
	DIV_GATE(CLK_TOP_APLL12_DIV_I2SOUT6, "cksys_apll12_div_i2sout6", "cksys_apll_i2sout6_m_sel",
		0x800, 11, 0x810, 8, 24),
	DIV_GATE(CLK_TOP_APLL12_DIV_FMI2S, "cksys_apll12_div_fmi2s", "cksys_apll_fmi2s_m_sel",
		0x800, 12, 0x814, 8, 0),
	DIV_GATE(CLK_TOP_APLL12_DIV_TDMOUT_M, "cksys_apll12_div_tdmout_m", "cksys_apll_tdmout_m_sel",
		0x800, 13, 0x814, 8, 8),
	DIV_GATE(CLK_TOP_APLL12_DIV_TDMOUT_B, "cksys_apll12_div_tdmout_b", "cksys_apll_tdmout_m_sel",
		0x800, 14, 0x814, 8, 16),
};

static const struct mtk_clk_desc top_ck_desc = {
	.factor_clks = top_divs,
	.num_factor_clks = ARRAY_SIZE(top_divs),
	.mux_clks = top_muxes,
	.num_mux_clks = ARRAY_SIZE(top_muxes),
	.composite_clks = top_aud_divs,
	.num_composite_clks = ARRAY_SIZE(top_aud_divs),
	.clk_lock = &mt6993_clk_lock,
};

static const struct of_device_id of_match_clk_mt6993_top[] = {
	{ .compatible = "mediatek,mt6993-cksys_top", .data = &top_ck_desc },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6993_top);

static int clk_mt6993_top_probe(struct platform_device *pdev)
{
	void __iomem *base = of_iomap(pdev->dev.of_node, 0);

	if (base) {
		dev_info(&pdev->dev,
			 "clk_cfg_6=0x%08x fenc0=0x%08x ck_sta=0x%08x\n",
			 readl(base + 0x070), readl(base + 0x270),
			 readl(base + 0x330));
		iounmap(base);
	}

	return mtk_clk_simple_probe(pdev);
}

static struct platform_driver clk_mt6993_top_drv = {
	.probe = clk_mt6993_top_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6993-topckgen",
		.of_match_table = of_match_clk_mt6993_top,
	},
};
static int __init clk_mt6993_top_init(void)
{
	return platform_driver_register(&clk_mt6993_top_drv);
}
subsys_initcall(clk_mt6993_top_init);

MODULE_DESCRIPTION("MediaTek MT6993 TOP clock generator driver");
MODULE_LICENSE("GPL");
