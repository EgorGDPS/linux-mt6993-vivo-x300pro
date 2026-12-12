// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2025 MediaTek Inc.
 */

#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs perao0_cg_regs = {
	.sta_ofs = 0x010,
	.set_ofs = 0x024,
	.clr_ofs = 0x028,
};

static const struct mtk_gate_regs perao1_cg_regs = {
	.sta_ofs = 0x014,
	.set_ofs = 0x02c,
	.clr_ofs = 0x030,
};

static const struct mtk_gate_regs perao1_hwv_regs = {
	.sta_ofs = 0x1261c,
	.set_ofs = 0x20054,
	.clr_ofs = 0x20058,
};

static const struct mtk_gate_regs perao2_cg_regs = {
	.sta_ofs = 0x018,
	.set_ofs = 0x034,
	.clr_ofs = 0x038,
};

#define GATE_PERAO0(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &perao0_cg_regs, _shift, &mtk_clk_gate_ops_setclr)

#define GATE_PERAO1(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &perao1_cg_regs, _shift, &mtk_clk_gate_ops_setclr)

#define GATE_HWV_PERAO1(_id, _name, _parent, _shift) {		\
	.id = _id,						\
	.name = _name,						\
	.parent_name = _parent,					\
	.regs = &perao1_cg_regs,				\
	.hwv_regs = &perao1_hwv_regs,				\
	.shift = _shift,					\
	.ops = &mtk_clk_gate_hwv_ops_setclr,			\
}

#define GATE_PERAO2(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &perao2_cg_regs, _shift, &mtk_clk_gate_ops_setclr)

static const struct mtk_fixed_factor perao_factors[] = {
	FACTOR_FLAGS(CLK_PERAO_U_UART0_BCLK_UART, "perao_u_uart0_bclk_uart", "perao_u_uart0_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_UART1_BCLK_UART, "perao_u_uart1_bclk_uart", "perao_u_uart1_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_UART2_BCLK_UART, "perao_u_uart2_bclk_uart", "perao_u_uart2_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_UART3_BCLK_UART, "perao_u_uart3_bclk_uart", "perao_u_uart3_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_UART4_BCLK_UART, "perao_u_uart4_bclk_uart", "perao_u_uart4_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_UART5_BCLK_UART, "perao_u_uart5_bclk_uart", "perao_u_uart5_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_X16W_PWM, "perao_u_pwm_x16w_pwm", "perao_u_pwm_x16w", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_X16W_BCLK_PWM, "perao_u_pwm_x16w_bclk_pwm", "perao_u_pwm_x16w_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK0_PWM, "perao_u_pwm_pwm_bclk0_pwm", "perao_u_pwm_pwm_bclk0", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK1_PWM, "perao_u_pwm_pwm_bclk1_pwm", "perao_u_pwm_pwm_bclk1", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK2_PWM, "perao_u_pwm_pwm_bclk2_pwm", "perao_u_pwm_pwm_bclk2", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK3_PWM, "perao_u_pwm_pwm_bclk3_pwm", "perao_u_pwm_pwm_bclk3", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK4_PWM, "perao_u_pwm_pwm_bclk4_pwm", "perao_u_pwm_pwm_bclk4", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK5_PWM, "perao_u_pwm_pwm_bclk5_pwm", "perao_u_pwm_pwm_bclk5", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK6_PWM, "perao_u_pwm_pwm_bclk6_pwm", "perao_u_pwm_pwm_bclk6", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK7_PWM, "perao_u_pwm_pwm_bclk7_pwm", "perao_u_pwm_pwm_bclk7", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK8_PWM, "perao_u_pwm_pwm_bclk8_pwm", "perao_u_pwm_pwm_bclk8", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_PWM_PWM_BCLK9_PWM, "perao_u_pwm_pwm_bclk9_pwm", "perao_u_pwm_pwm_bclk9", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI0_BCLK_SPI, "perao_u_spi0_bclk_spi", "perao_u_spi0_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI1_BCLK_SPI, "perao_u_spi1_bclk_spi", "perao_u_spi1_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI2_BCLK_SPI, "perao_u_spi2_bclk_spi", "perao_u_spi2_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI3_BCLK_SPI, "perao_u_spi3_bclk_spi", "perao_u_spi3_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI4_BCLK_SPI, "perao_u_spi4_bclk_spi", "perao_u_spi4_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI5_BCLK_SPI, "perao_u_spi5_bclk_spi", "perao_u_spi5_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI6_BCLK_SPI, "perao_u_spi6_bclk_spi", "perao_u_spi6_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_SPI7_BCLK_SPI, "perao_u_spi7_bclk_spi", "perao_u_spi7_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_AP_DMA_X32W_BCLK_UART, "perao_u_ap_dma_x32w_bclk_uart", "perao_u_ap_dma_x32w_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_AP_DMA_X32W_BCLK_I2C, "perao_u_ap_dma_x32w_bclk_i2c", "perao_u_ap_dma_x32w_bclk", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC1_MSDC_SRC_MSDC, "perao_u_msdc1_msdc_src_msdc", "perao_u_msdc1_msdc_src", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC1_MSDC, "perao_u_msdc1_msdc", "perao_u_msdc1", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC1_AXI_MSDC, "perao_u_msdc1_axi_msdc", "perao_u_msdc1_axi", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC1_H_WRAP_MSDC, "perao_u_msdc1_h_wrap_msdc", "perao_u_msdc1_h_wrap", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC2_MSDC_SRC_MSDC, "perao_u_msdc2_msdc_src_msdc", "perao_u_msdc2_msdc_src", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC2_MSDC, "perao_u_msdc2_msdc", "perao_u_msdc2", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC2_AXI_MSDC, "perao_u_msdc2_axi_msdc", "perao_u_msdc2_axi", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PERAO_U_MSDC2_H_WRAP_MSDC, "perao_u_msdc2_h_wrap_msdc", "perao_u_msdc2_h_wrap", 1, 1, CLK_SET_RATE_PARENT),
};

static const struct mtk_gate perao_clks[] = {
	GATE_PERAO0(CLK_PERAO_U_UART0_BCLK, "perao_u_uart0_bclk", "cksys_uart_ck", 0),
	GATE_PERAO0(CLK_PERAO_U_UART1_BCLK, "perao_u_uart1_bclk", "cksys_uart_ck", 1),
	GATE_PERAO0(CLK_PERAO_U_UART2_BCLK, "perao_u_uart2_bclk", "cksys_uart_ck", 2),
	GATE_PERAO0(CLK_PERAO_U_UART3_BCLK, "perao_u_uart3_bclk", "cksys_uart_ck", 3),
	GATE_PERAO0(CLK_PERAO_U_UART4_BCLK, "perao_u_uart4_bclk", "cksys_uart_ck", 4),
	GATE_PERAO0(CLK_PERAO_U_UART5_BCLK, "perao_u_uart5_bclk", "cksys_uart_ck", 5),
	GATE_PERAO0(CLK_PERAO_U_PWM_X16W, "perao_u_pwm_x16w", "cksys_peri_axi_peri_ck", 12),
	GATE_PERAO0(CLK_PERAO_U_PWM_X16W_BCLK, "perao_u_pwm_x16w_bclk", "cksys_vlp_f26m_ck", 13),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK0, "perao_u_pwm_pwm_bclk0", NULL, 14),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK1, "perao_u_pwm_pwm_bclk1", NULL, 15),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK2, "perao_u_pwm_pwm_bclk2", NULL, 16),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK3, "perao_u_pwm_pwm_bclk3", NULL, 17),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK4, "perao_u_pwm_pwm_bclk4", NULL, 18),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK5, "perao_u_pwm_pwm_bclk5", NULL, 19),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK6, "perao_u_pwm_pwm_bclk6", NULL, 20),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK7, "perao_u_pwm_pwm_bclk7", NULL, 21),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK8, "perao_u_pwm_pwm_bclk8", NULL, 22),
	GATE_PERAO0(CLK_PERAO_U_PWM_PWM_BCLK9, "perao_u_pwm_pwm_bclk9", NULL, 23),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI0_BCLK, "perao_u_spi0_bclk", "cksys_spi0_b_ck", 0),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI1_BCLK, "perao_u_spi1_bclk", "cksys_spi1_b_ck", 2),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI2_BCLK, "perao_u_spi2_bclk", "cksys_spi2_b_ck", 3),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI3_BCLK, "perao_u_spi3_bclk", "cksys_spi3_b_ck", 4),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI4_BCLK, "perao_u_spi4_bclk", "cksys_spi4_b_ck", 5),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI5_BCLK, "perao_u_spi5_bclk", "cksys_spi5_b_ck", 6),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI6_BCLK, "perao_u_spi6_bclk", "cksys_spi6_b_ck", 7),
	GATE_HWV_PERAO1(CLK_PERAO_U_SPI7_BCLK, "perao_u_spi7_bclk", "cksys_spi7_b_ck", 8),
	GATE_PERAO1(CLK_PERAO_U_AP_DMA_X32W_BCLK, "perao_u_ap_dma_x32w_bclk", "cksys_peri_axi_peri_ck", 26),
	GATE_PERAO2(CLK_PERAO_U_MSDC1_MSDC_SRC, "perao_u_msdc1_msdc_src", "cksys_msdc30_1_src_ck", 1),
	GATE_PERAO2(CLK_PERAO_U_MSDC1, "perao_u_msdc1", "cksys_msdc30_1_h_ck", 2),
	GATE_PERAO2(CLK_PERAO_U_MSDC1_AXI, "perao_u_msdc1_axi", "cksys_peri_axi_peri_ck", 3),
	GATE_PERAO2(CLK_PERAO_U_MSDC1_H_WRAP, "perao_u_msdc1_h_wrap", "cksys_peri_axi_peri_ck", 4),
	GATE_PERAO2(CLK_PERAO_U_MSDC2_MSDC_SRC, "perao_u_msdc2_msdc_src", "cksys_msdc30_2_src_ck", 10),
	GATE_PERAO2(CLK_PERAO_U_MSDC2, "perao_u_msdc2", "cksys_msdc30_2_h_ck", 11),
	GATE_PERAO2(CLK_PERAO_U_MSDC2_AXI, "perao_u_msdc2_axi", "cksys_peri_axi_peri_ck", 12),
	GATE_PERAO2(CLK_PERAO_U_MSDC2_H_WRAP, "perao_u_msdc2_h_wrap", "cksys_peri_axi_peri_ck", 13),
};

static const struct mtk_clk_desc perao_desc = {
	.clks = perao_clks,
	.num_clks = ARRAY_SIZE(perao_clks),
	.factor_clks = perao_factors,
	.num_factor_clks = ARRAY_SIZE(perao_factors),
};

static const struct mtk_gate_regs usb_ao_cg_regs = {
	.sta_ofs = 0x010,
	.set_ofs = 0x024,
	.clr_ofs = 0x028,
};

#define GATE_USBAO(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &usb_ao_cg_regs, _shift, &mtk_clk_gate_ops_setclr)

static const struct mtk_fixed_factor usb_ao_factors[] = {
	FACTOR_FLAGS(CLK_USBAO_USB0_SSUSB0_FRMCNT_SSUSB, "usb_ao_usb0_ssusb0_frmcnt_ssusb", "usb_ao_usb0_ssusb0_frmcnt", 1, 1, CLK_SET_RATE_PARENT),
};

static const struct mtk_gate usb_ao_clks[] = {
	GATE_USBAO(CLK_USBAO_USB0_SSUSB0_FRMCNT, "usb_ao_usb0_ssusb0_frmcnt", "cksys_vlp_usb_vlpwire", 2),
};

static const struct mtk_clk_desc usb_ao_desc = {
	.clks = usb_ao_clks,
	.num_clks = ARRAY_SIZE(usb_ao_clks),
	.factor_clks = usb_ao_factors,
	.num_factor_clks = ARRAY_SIZE(usb_ao_factors),
};

static const struct mtk_gate_regs ufs0ao0_cg_regs = {
	.sta_ofs = 0x104,
	.set_ofs = 0x108,
	.clr_ofs = 0x10c,
};

static const struct mtk_gate_regs ufs0ao1_cg_regs = {
	.sta_ofs = 0x004,
	.set_ofs = 0x008,
	.clr_ofs = 0x00c,
};

#define GATE_UFSAO0(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &ufs0ao0_cg_regs, _shift, &mtk_clk_gate_ops_setclr)

#define GATE_UFSAO1(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &ufs0ao1_cg_regs, _shift, &mtk_clk_gate_ops_setclr)

static const struct mtk_fixed_factor ufs0ao_factors[] = {
	FACTOR_FLAGS(CLK_UFSAO_UNIPRO_TX_SYM_UFS, "ufs0ao_unipro_tx_sym_ufs", "ufs0ao_unipro_tx_sym", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_UNIPRO_RX_SYM0_UFS, "ufs0ao_unipro_rx_sym0_ufs", "ufs0ao_unipro_rx_sym0", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_UNIPRO_RX_SYM1_UFS, "ufs0ao_unipro_rx_sym1_ufs", "ufs0ao_unipro_rx_sym1", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_UNIPRO_SYS_UFS, "ufs0ao_unipro_sys_ufs", "ufs0ao_unipro_sys", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_UNIPRO_SAP_UFS, "ufs0ao_unipro_sap_ufs", "ufs0ao_unipro_sap", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_U_PHY_SAP_UFS, "ufs0ao_u_phy_sap_ufs", "ufs0ao_u_phy_sap", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_U_PHY_AHB_S_BUSCK_UFS, "ufs0ao_u_phy_ahb_s_busck_ufs", "ufs0ao_u_phy_ahb_s_busck", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_UFSHCI_UFS_UFS, "ufs0ao_ufshci_ufs_ufs", "ufs0ao_ufshci_ufs", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_UFSAO_UFSHCI_AES_UFS, "ufs0ao_ufshci_aes_ufs", "ufs0ao_ufshci_aes", 1, 1, CLK_SET_RATE_PARENT),
};

static const struct mtk_gate ufs0ao_clks[] = {
	GATE_UFSAO1(CLK_UFSAO_UNIPRO_TX_SYM, "ufs0ao_unipro_tx_sym", "cksys_vlp_f26m_ck", 0),
	GATE_UFSAO1(CLK_UFSAO_UNIPRO_RX_SYM0, "ufs0ao_unipro_rx_sym0", "cksys_vlp_f26m_ck", 1),
	GATE_UFSAO1(CLK_UFSAO_UNIPRO_RX_SYM1, "ufs0ao_unipro_rx_sym1", "cksys_vlp_f26m_ck", 2),
	GATE_UFSAO1(CLK_UFSAO_UNIPRO_SYS, "ufs0ao_unipro_sys", "cksys_u_0_ck", 3),
	GATE_UFSAO1(CLK_UFSAO_UNIPRO_SAP, "ufs0ao_unipro_sap", "cksys_vlp_f26m_ck", 4),
	GATE_UFSAO1(CLK_UFSAO_U_PHY_SAP, "ufs0ao_u_phy_sap", "cksys_vlp_f26m_ck", 8),
	GATE_UFSAO1(CLK_UFSAO_U_PHY_AHB_S_BUSCK, "ufs0ao_u_phy_ahb_s_busck", "cksys_peri_axi_ufs0_ck", 9),
	GATE_UFSAO0(CLK_UFSAO_UFSHCI_UFS, "ufs0ao_ufshci_ufs", "cksys_u_0_ck", 0),
	GATE_UFSAO0(CLK_UFSAO_UFSHCI_AES, "ufs0ao_ufshci_aes", "cksys_aes_ufsfde_0_ck", 1),
};

static const struct mtk_clk_desc ufs0ao_desc = {
	.clks = ufs0ao_clks,
	.num_clks = ARRAY_SIZE(ufs0ao_clks),
	.factor_clks = ufs0ao_factors,
	.num_factor_clks = ARRAY_SIZE(ufs0ao_factors),
};

static const struct mtk_gate_regs pextp0_cg_regs = {
	.sta_ofs = 0x014,
	.set_ofs = 0x018,
	.clr_ofs = 0x01c,
};

#define GATE_PEXTP0(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &pextp0_cg_regs, _shift, &mtk_clk_gate_ops_setclr)

static const struct mtk_fixed_factor pextp0_factors[] = {
	FACTOR_FLAGS(CLK_PEXTP0_MAC0_TL_PEXTP, "pextp0_mac0_tl_pextp", "pextp0_mac0_tl", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PEXTP0_MAC0_REF_PEXTP, "pextp0_mac0_ref_pextp", "pextp0_mac0_ref", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PEXTP0_PHY0_MCU_BUS_PEXTP, "pextp0_phy0_mcu_bus_pextp", "pextp0_phy0_mcu_bus", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PEXTP0_PHY0_PEXTP_REF_PEXTP, "pextp0_phy0_pextp_ref_pextp", "pextp0_phy0_pextp_ref", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PEXTP0_MAC0_AXI_250_PEXTP, "pextp0_mac0_axi_250_pextp", "pextp0_mac0_axi_250", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PEXTP0_MAC0_AHB_APB_PEXTP, "pextp0_mac0_ahb_apb_pextp", "pextp0_mac0_ahb_apb", 1, 1, CLK_SET_RATE_PARENT),
	FACTOR_FLAGS(CLK_PEXTP0_MAC0_PL_P_PEXTP, "pextp0_mac0_pl_p_pextp", "pextp0_mac0_pl_p", 1, 1, CLK_SET_RATE_PARENT),
};

static const struct mtk_gate pextp0_clks[] = {
	GATE_PEXTP0(CLK_PEXTP0_MAC0_TL, "pextp0_mac0_tl", "cksys_vlp_f26m_ck", 0),
	GATE_PEXTP0(CLK_PEXTP0_MAC0_REF, "pextp0_mac0_ref", "cksys_vlp_f26m_ck", 1),
	GATE_PEXTP0(CLK_PEXTP0_PHY0_MCU_BUS, "pextp0_phy0_mcu_bus", "cksys_vlp_f26m_ck", 6),
	GATE_PEXTP0(CLK_PEXTP0_PHY0_PEXTP_REF, "pextp0_phy0_pextp_ref", "cksys_vlp_f26m_ck", 7),
	GATE_PEXTP0(CLK_PEXTP0_MAC0_AXI_250, "pextp0_mac0_axi_250", "cksys_peri_m_pextp0_ck", 12),
	GATE_PEXTP0(CLK_PEXTP0_MAC0_AHB_APB, "pextp0_mac0_ahb_apb", "cksys_peri_axi_pextp0_ck", 13),
	GATE_PEXTP0(CLK_PEXTP0_MAC0_PL_P, "pextp0_mac0_pl_p", "cksys_vlp_f26m_ck", 14),
};

static const struct mtk_clk_desc pextp0_desc = {
	.clks = pextp0_clks,
	.num_clks = ARRAY_SIZE(pextp0_clks),
	.factor_clks = pextp0_factors,
	.num_factor_clks = ARRAY_SIZE(pextp0_factors),
};

static const struct of_device_id of_match_clk_mt6993_peri[] = {
	{ .compatible = "mediatek,mt6993-pericfg_ao", .data = &perao_desc },
	{ .compatible = "mediatek,mt6993-usb0cfg_ao", .data = &usb_ao_desc },
	{ .compatible = "mediatek,mt6993-ufs0cfg_ao", .data = &ufs0ao_desc },
	{ .compatible = "mediatek,mt6993-pextp0cfg_ao", .data = &pextp0_desc },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6993_peri);

static int clk_mt6993_peri_probe(struct platform_device *pdev)
{
	int ret;

	ret = mtk_clk_simple_probe(pdev);
	if (ret)
		return ret;

	if (of_device_is_compatible(pdev->dev.of_node, "simple-mfd"))
		return devm_of_platform_populate(&pdev->dev);

	return 0;
}

static struct platform_driver clk_mt6993_peri_drv = {
	.probe = clk_mt6993_peri_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6993-peri",
		.of_match_table = of_match_clk_mt6993_peri,
	},
};
static int __init clk_mt6993_peri_init(void)
{
	return platform_driver_register(&clk_mt6993_peri_drv);
}
subsys_initcall(clk_mt6993_peri_init);

MODULE_DESCRIPTION("MediaTek MT6993 peripheral and IO AO clocks driver");
MODULE_LICENSE("GPL");
