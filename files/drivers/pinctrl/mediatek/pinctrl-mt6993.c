// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2025 MediaTek Inc.
 * Minimal MediaTek MT6993 (Dimensity 9500) Pinctrl + EINT driver using pinctrl-paris.
 */

#include <linux/module.h>
#include "pinctrl-mtk-mt6993.h"
#include "pinctrl-paris.h"

static const struct mtk_pin_field_calc mt6993_pin_mode_range[] = {
	PIN_FIELD(0, 251, 0x0300, 0x10, 0, 4),
};

static const struct mtk_pin_field_calc mt6993_pin_dir_range[] = {
	PIN_FIELD(0, 251, 0x0000, 0x10, 0, 1),
};

static const struct mtk_pin_field_calc mt6993_pin_di_range[] = {
	PIN_FIELD(0, 251, 0x0200, 0x10, 0, 1),
};

static const struct mtk_pin_field_calc mt6993_pin_do_range[] = {
	PIN_FIELD(0, 251, 0x0100, 0x10, 0, 1),
};

static const struct mtk_pin_reg_calc mt6993_reg_cals[PINCTRL_PIN_REG_MAX] = {
	[PINCTRL_PIN_REG_MODE] = MTK_RANGE(mt6993_pin_mode_range),
	[PINCTRL_PIN_REG_DIR] = MTK_RANGE(mt6993_pin_dir_range),
	[PINCTRL_PIN_REG_DI] = MTK_RANGE(mt6993_pin_di_range),
	[PINCTRL_PIN_REG_DO] = MTK_RANGE(mt6993_pin_do_range),
};

static const char * const mt6993_pinctrl_register_base_names[] = {
	"gpio", "iocfg_rb0", "iocfg_rb1",
	"iocfg_rm0", "iocfg_rm1", "iocfg_rm2", "iocfg_rm3",
	"iocfg_lb0", "iocfg_lb1", "iocfg_lb2",
	"iocfg_lt", "iocfg_lm0", "iocfg_lm1",
	"iocfg_tm0", "iocfg_tm1",
};

static const struct mtk_eint_hw mt6993_eint_hw = {
	.port_mask = 0xf,
	.ports     = 3,
	.ap_num    = ARRAY_SIZE(eint_pins_mt6993),
	.db_cnt    = 40,
	.db_time   = debounce_time_mt6765,
};

static const struct mtk_pin_soc mt6993_data = {
	.reg_cal = mt6993_reg_cals,
	.pins = mtk_pins_mt6993,
	.npins = ARRAY_SIZE(mtk_pins_mt6993),
	.ngrps = ARRAY_SIZE(mtk_pins_mt6993),
	.eint_hw = &mt6993_eint_hw,
	.eint_pin = eint_pins_mt6993,
	.nfuncs = 8,
	.gpio_m = 0,
	.base_names = mt6993_pinctrl_register_base_names,
	.nbase_names = ARRAY_SIZE(mt6993_pinctrl_register_base_names),
};

static const struct of_device_id mt6993_pinctrl_of_match[] = {
	{ .compatible = "mediatek,mt6993-pinctrl", .data = &mt6993_data },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, mt6993_pinctrl_of_match);

static struct platform_driver mt6993_pinctrl_driver = {
	.driver = {
		.name = "mt6993-pinctrl",
		.of_match_table = mt6993_pinctrl_of_match,
		.pm = pm_sleep_ptr(&mtk_paris_pinctrl_pm_ops),
	},
	.probe = mtk_paris_pinctrl_probe,
};

static int __init mt6993_pinctrl_init(void)
{
	return platform_driver_register(&mt6993_pinctrl_driver);
}
arch_initcall(mt6993_pinctrl_init);

MODULE_DESCRIPTION("MediaTek MT6993 Pinctrl Driver");
MODULE_LICENSE("GPL");
