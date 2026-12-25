// SPDX-License-Identifier: GPL-2.0
/*
 * MT6993 connectivity block ("conninfra") for the GPS receiver.
 *
 * On this chip only GPS lives here; Wi-Fi and Bluetooth are a separate chip.
 * The register sequences are MediaTek's (mt6993_*.c), this file replaces their
 * driver framework: supply, power domain, reference counting and the API the
 * GPS driver uses.
 */
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/regmap.h>
#include <linux/spmi.h>
#include <dt-bindings/clock/mediatek,mt6993-clk.h>

#include "plat_def.h"
#include "conninfra.h"
#include "connsys_debug_utility.h"
#include "consys_reg_util.h"
#include "connsys_smc.h"
#include "mt6993_consys_reg.h"
#include "mt6993_consys_reg_offset.h"
#include "mt6993.h"
#include "mt6993_pos.h"
#include "mt6993_pos_gen.h"
#include "mt6993_soc.h"

/* MT6661 number 3, LDO LNC0_8: high nibble 0.5 V + 0.1 V steps */
#define VSEL		0x024b
#define VSEL_1V8	0xd0
#define EN		0x2087
#define EN_SET		0x2088
#define EN_CLR		0x2089

/* MT6687 clock chip: bit 0 set means a 52 MHz crystal */
#define XO_DIGBUF_ELR	0x07ec

#define CKSYS		0x1c210000
#define CLK_CFG_6_SET	0x74
#define CLK_CFG_6_CLR	0x78
#define AP2CONN_HOST_SEL BIT(24)

/* The bootloader puts Wi-Fi memory first, the block shared with GPS right after */
#define EMI_SIZE	0xa00000

static unsigned long emi_base;
module_param(emi_base, ulong, 0444);
MODULE_PARM_DESC(emi_base, "Address of the consys_emi block the bootloader set up");

static const struct { u32 base, size; } regs[CONSYS_BASE_ADDR_MAX] = {
	{ 0x40000000, 0x480 }, { 0x40001000, 0x658 }, { 0x40003000, 0x204 },
	{ 0x4000e000, 0x124 }, { 0x40011000, 0x138 }, { 0x40012000, 0xbc },
	{ 0x40023000, 0x1000 }, { 0x40041000, 0x128 }, { 0x40042000, 0x324 },
	{ 0x4004b000, 0x414 }, { 0x4004d000, 0x41c }, { 0x40050000, 0x2000 },
	{ 0x40060000, 0xbf8 }, { 0x40070000, 0x7004 }, { 0x1002c000, 0xb04 },
	{ 0x1c004000, 0x9004 }, { 0x1c011000, 0x918 },
};

static DEFINE_MUTEX(lock);
static struct regmap *pmic;
static struct clk *pd;
static void __iomem *cksys;
static unsigned int users;
static int wake_users;

static struct regmap *find_pmic(const char *compatible, u32 want)
{
	struct device_node *np = NULL;
	struct regmap *m = NULL;
	struct spmi_device *s;
	u32 reg;

	while ((np = of_find_compatible_node(np, NULL, compatible))) {
		if (of_property_read_u32(np, "reg", &reg) || reg != want)
			continue;
		s = spmi_find_device_by_of_node(np);
		if (s) {
			m = dev_get_regmap(&s->dev, NULL);
			put_device(&s->dev);
		}
		of_node_put(np);
		break;
	}
	return m;
}

/* --- what the sequence files call --- */

int consys_co_clock_type_mt6993(void)
{
	static int type = -1;
	unsigned int v;
	struct regmap *m;

	if (type >= 0)
		return type;
	type = CONNSYS_CLOCK_SCHEMATIC_26M_COTMS;
	m = find_pmic("mediatek,mt6687", 9);
	if (m && !regmap_read(m, XO_DIGBUF_ELR, &v) && (v & 1))
		type = CONNSYS_CLOCK_SCHEMATIC_52M_COTMS;
	pr_info("conninfra: %s MHz crystal\n",
		type == CONNSYS_CLOCK_SCHEMATIC_52M_COTMS ? "52" : "26");
	return type;
}

int consys_platform_spm_conn_ctrl_mt6993(unsigned int enable)
{
	int check;

	if (enable)
		return clk_prepare_enable(pd);
	CONSYS_SET_BIT(CONN_HOST_CSR_TOP_CONN_CONN2EMI_TX_SLEEP_PROTECT_CTRL_CSR_ADDR, 1);
	CONSYS_REG_BIT_POLLING(CONN_HOST_CSR_TOP_CONN_INFRA_AXI_LAYER_SLPPROT_STA_ADDR,
			       2, 1, 100, 500, check);
	if (check)
		pr_warn("conninfra: bus did not go to sleep\n");
	clk_disable_unprepare(pd);
	return 0;
}

/* --- power --- */

static int supply(bool on)
{
	unsigned int v;
	int ret;

	if (!on)
		return regmap_write(pmic, EN_CLR, 1);
	ret = regmap_read(pmic, VSEL, &v);
	if (ret)
		return ret;
	if (v != VSEL_1V8) {
		pr_err("conninfra: supply is set to %02x, not 1.8 V\n", v);
		return -EINVAL;
	}
	ret = regmap_write(pmic, EN_SET, 1);
	usleep_range(1000, 1500);
	return ret ?: regmap_read(pmic, EN, &v) ?: ((v & 1) ? 0 : -EIO);
}

static void host_clock(bool pll)
{
	writel(readl(cksys + (pll ? CLK_CFG_6_SET : CLK_CFG_6_CLR)) | AP2CONN_HOST_SEL,
	       cksys + (pll ? CLK_CFG_6_SET : CLK_CFG_6_CLR));
	udelay(20);
}

static int first_on(void)
{
	struct arm_smccc_res res;
	int ret;

	ret = supply(true);
	if (ret)
		return ret;
	host_clock(true);
	ret = consys_conninfra_on_power_ctrl_mt6993(1);
	if (ret)
		goto off;
	ret = consys_polling_chipid_mt6993();
	if (ret)
		goto domain_off;

	/* The firmware points the GPS processor at its memory */
	arm_smccc_smc(MTK_SIP_KERNEL_CONNSYS_CONTROL, SMC_CONNSYS_EMI_SET_REMAPPING_REG_OPID,
		      CONN_HW_VER_MT6993, CONNSYS_A_DIE_ID_MT6993, 0, 0, 0, 0, &res);
	if (res.a0) {
		pr_err("conninfra: firmware refused the memory setup: %ld\n", (long)res.a0);
		ret = -EIO;
		goto domain_off;
	}
	connsys_d_die_cfg_mt6993();
	connsys_spi_master_cfg_mt6993(0, 1);
	connsys_afe_sw_patch_mt6993_atf();
	connsys_subsys_pll_initial_mt6993();
	return 0;

domain_off:
	consys_conninfra_on_power_ctrl_mt6993(0);
off:
	host_clock(false);
	supply(false);
	return ret;
}

int conninfra_pwr_on(enum consys_drv_type drv)
{
	int ret = 0;

	guard(mutex)(&lock);
	if (users & BIT(drv))
		return 0;
	if (!users) {
		ret = first_on();
		if (ret) {
			pr_err("conninfra: power on failed: %d\n", ret);
			return CONNINFRA_POWER_ON_D_DIE_FAIL;
		}
		wake_users = 0;
	}
	consys_subsys_status_update_mt6993(true, drv);
	if (!users)
		connsys_low_power_setting_mt6993(0, BIT(drv));
	users |= BIT(drv);
	return 0;
}
EXPORT_SYMBOL(conninfra_pwr_on);

static int wake(void)
{
	int ret = 0;

	lockdep_assert_held(&lock);
	if (!wake_users)
		ret = consys_conninfra_wakeup_mt6993();
	if (!ret)
		wake_users++;
	return ret;
}

static void unwake(void)
{
	if (!--wake_users)
		consys_conninfra_sleep_mt6993();
}

int conninfra_pwr_off(enum consys_drv_type drv)
{
	guard(mutex)(&lock);
	if (!(users & BIT(drv)))
		return 0;
	if (!wake()) {
		consys_subsys_status_update_mt6993(false, drv);
		unwake();
	}
	users &= ~BIT(drv);
	if (!users) {
		if (consys_conninfra_wakeup_mt6993())
			pr_warn("conninfra: did not wake up for power off\n");
		consys_conninfra_on_power_ctrl_mt6993(0);
		host_clock(false);
		supply(false);
	}
	return 0;
}
EXPORT_SYMBOL(conninfra_pwr_off);

/* --- services --- */

#define SPI_CALL(call) ({						\
	int _r = CONNINFRA_SPI_OP_FAIL;					\
	mutex_lock(&lock);						\
	if (users && !wake()) {						\
		_r = call;						\
		unwake();						\
	}								\
	mutex_unlock(&lock);						\
	_r; })

int conninfra_spi_read(enum sys_spi_subsystem s, unsigned int addr, unsigned int *data)
{
	return s < SYS_SPI_MAX ? SPI_CALL(consys_spi_read_mt6993(s, addr, data)) : CONNINFRA_SPI_OP_FAIL;
}
EXPORT_SYMBOL(conninfra_spi_read);

int conninfra_spi_write(enum sys_spi_subsystem s, unsigned int addr, unsigned int data)
{
	return s < SYS_SPI_MAX ? SPI_CALL(consys_spi_write_mt6993(s, addr, data)) : CONNINFRA_SPI_OP_FAIL;
}
EXPORT_SYMBOL(conninfra_spi_write);

int conninfra_spi_update_bits(enum sys_spi_subsystem s, unsigned int addr, unsigned int data, unsigned int mask)
{
	return s < SYS_SPI_MAX ? SPI_CALL(consys_spi_update_bits_mt6993(s, addr, data, mask)) : CONNINFRA_SPI_OP_FAIL;
}
EXPORT_SYMBOL(conninfra_spi_update_bits);

/* The second radio bus, the A-die clock control and the bus clock control do not exist on MT6993. */
int conninfra_spi_1_read(enum sys_spi_subsystem s, unsigned int addr, unsigned int *data) { return CONNINFRA_SPI_OP_FAIL; }
EXPORT_SYMBOL(conninfra_spi_1_read);
int conninfra_spi_1_write(enum sys_spi_subsystem s, unsigned int addr, unsigned int data) { return CONNINFRA_SPI_OP_FAIL; }
EXPORT_SYMBOL(conninfra_spi_1_write);
int conninfra_adie_top_ck_en_on(enum consys_adie_ctl_type type) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(conninfra_adie_top_ck_en_on);
int conninfra_adie_top_ck_en_off(enum consys_adie_ctl_type type) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(conninfra_adie_top_ck_en_off);
int conninfra_bus_clock_ctrl(enum consys_drv_type drv, unsigned int clock, int status) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(conninfra_bus_clock_ctrl);
void conninfra_config_setup(void) { }
EXPORT_SYMBOL(conninfra_config_setup);

int conninfra_get_clock_schematic(void)
{
	return consys_co_clock_type_mt6993();
}
EXPORT_SYMBOL(conninfra_get_clock_schematic);

unsigned int conninfra_get_ic_info(enum connsys_ic_info_type type)
{
	switch (type) {
	case CONNSYS_SOC_CHIPID: return PLATFORM_SOC_CHIP_MT6993;
	case CONNSYS_HW_VER: return CONN_HW_VER_MT6993;
	case CONNSYS_ADIE_CHIPID:
	case CONNSYS_GPS_ADIE_CHIPID: return CONNSYS_A_DIE_ID_MT6993;
	default: return 0;
	}
}
EXPORT_SYMBOL(conninfra_get_ic_info);

void conninfra_get_emi_phy_addr(enum connsys_emi_type type, phys_addr_t *base, unsigned int *size)
{
	*base = type == CONNSYS_EMI_FW ? emi_base : 0;
	*size = type == CONNSYS_EMI_FW ? EMI_SIZE : 0;
}
EXPORT_SYMBOL(conninfra_get_emi_phy_addr);

int conninfra_reg_readable(void)
{
	return READ_ONCE(users) ? consys_check_reg_readable_mt6993() : 0;
}
EXPORT_SYMBOL(conninfra_reg_readable);

int conninfra_reg_readable_for_coredump(void)
{
	return !!READ_ONCE(users);
}
EXPORT_SYMBOL(conninfra_reg_readable_for_coredump);

int conninfra_is_bus_hang(void)
{
	return READ_ONCE(users) ? consys_is_bus_hang_mt6993() : 0;
}
EXPORT_SYMBOL(conninfra_is_bus_hang);

int conninfra_trigger_whole_chip_rst(enum consys_drv_type drv, char *reason)
{
	pr_err("conninfra: driver %d asked for a reset: %s\n", drv, reason);
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(conninfra_trigger_whole_chip_rst);

int conninfra_sub_drv_ops_register(enum consys_drv_type drv, struct sub_drv_ops_cb *cb) { return 0; }
EXPORT_SYMBOL(conninfra_sub_drv_ops_register);
int conninfra_sub_drv_ops_unregister(enum consys_drv_type drv) { return 0; }
EXPORT_SYMBOL(conninfra_sub_drv_ops_unregister);

/* --- module --- */

static void cleanup(void)
{
	int i;

	consys_debug_deinit_mt6993();
	for (i = 0; i < CONSYS_BASE_ADDR_MAX; i++)
		if (g_conn_reg_mt6993.reg_base_addr[i].vir_addr)
			iounmap((void __iomem *)g_conn_reg_mt6993.reg_base_addr[i].vir_addr);
	if (cksys)
		iounmap(cksys);
	if (!IS_ERR_OR_NULL(pd))
		clk_put(pd);
}

static int __init conninfra_init(void)
{
	struct of_phandle_args a = { .args_count = 1, .args = { CLK_PD_AP_CONN_CONNSYS } };
	int i;

	if (!emi_base || emi_base & 0xffff)
		return -EINVAL;
	pmic = find_pmic("mediatek,mt6661", 3);
	a.np = of_find_compatible_node(NULL, NULL, "mediatek,mt6993-ap_pd_clk");
	if (!pmic || !a.np) {
		of_node_put(a.np);
		return -ENODEV;
	}
	pd = of_clk_get_from_provider(&a);
	of_node_put(a.np);
	cksys = ioremap(CKSYS, 0x80);
	if (IS_ERR(pd) || !cksys)
		goto fail;
	for (i = 0; i < CONSYS_BASE_ADDR_MAX; i++) {
		struct consys_reg_base_addr *b = &g_conn_reg_mt6993.reg_base_addr[i];

		b->phy_addr = regs[i].base;
		b->size = regs[i].size;
		b->vir_addr = (unsigned long)ioremap(regs[i].base, regs[i].size);
		if (!b->vir_addr)
			goto fail;
	}
	consys_debug_init_mt6993();
	return 0;
fail:
	cleanup();
	return -ENOMEM;
}
module_init(conninfra_init);

static void __exit conninfra_exit(void)
{
	int i;

	for (i = 0; i < CONNDRV_TYPE_MAX; i++)
		conninfra_pwr_off(i);
	cleanup();
}
module_exit(conninfra_exit);
MODULE_DESCRIPTION("MT6993 connectivity block for GPS");
MODULE_LICENSE("GPL");
