// SPDX-License-Identifier: GPL-2.0-only
/* PD2502 experimental sink, independent of the vendor Android TCPM. */
#include <linux/bitfield.h>
#include <linux/interrupt.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/unaligned.h>
#include <linux/usb/tcpci.h>
#include <linux/usb/tcpm.h>
#include <linux/delay.h>
#include "policy.h"
#include "pd2502-tcpm.h"

#define MT_REG(r) (0x400 + (r))
/* The four BMC PHY settings in PD2502 mt6379_tcpc_init. */
static const u8 phy_reg[] = { 0x80, 0x81, 0x82, 0x86 };
static const u8 phy_value[] = { 0x74, 0x3a, 0x82, 0x36 };

enum mt_tx_pending {
	MT_TX_NONE = 0,
	MT_TX_SOP,
	MT_TX_HARD_RESET,
};

struct mt_pd {
	struct tcpc_dev tcpc;
	struct tcpm_port *port;
	struct regmap *map;
	struct power_supply *usb;
	struct task_struct *thread;
	struct mutex input_lock;
	struct device *dev;
	unsigned int caps[7];
	bool failed;
	bool pps;
	atomic_t resample;
	atomic_t tx_pending;
	u8 masks[3];
	u8 ctrl[4];
	u8 hdr;
	u8 saved_phy[ARRAY_SIZE(phy_reg)];
	u8 saved_mode;
};

#define to_pd(t) container_of(t, struct mt_pd, tcpc)

static int write_limit(struct mt_pd *p, unsigned int ma)
{
	return pd2502_tcpm_limit(p->usb, ma * 1000);
}

static int apply_limit(struct mt_pd *p, unsigned int ma)
{
	int ret;

	mutex_lock(&p->input_lock);
	if (READ_ONCE(p->failed) && ma > 100) {
		ret = -EIO;
	} else {
		ret = write_limit(p, ma);
		if (ret && ma > 100)
			write_limit(p, 100);
	}
	mutex_unlock(&p->input_lock);
	return ret;
}

static int limit(struct tcpc_dev *t, u32 ma, u32 mv)
{
	struct mt_pd *p = to_pd(t);
	union power_supply_propval v;
	/* On PPS the charge pumps carry the current, keep the buck at its floor. */
	unsigned int target = READ_ONCE(p->pps) ? 100 : input_ma(ma, mv);
	int ret, i;

	if (READ_ONCE(p->failed))
		return -EIO;
	if (target > 500) {
		for (i = 0; i < 3; i++) {
			ret = power_supply_get_property(p->usb, POWER_SUPPLY_PROP_VOLTAGE_NOW, &v);
			if (!ret && valid_vbus(v.intval, mv))
				break;
			usleep_range(5000, 6000);
		}
		if (i == 3) {
			dev_warn(p->dev, "Input is not at %u mV (%d uV, %d), staying at 100 mA\n",
				 mv, ret ? 0 : v.intval, ret);
			target = 100;
		}
	}
	return apply_limit(p, target);
}

static int configure_phy(struct mt_pd *p, const u8 *values)
{
	unsigned int i, v;
	int ret, result = 0;

	for (i = 0; i < ARRAY_SIZE(phy_reg); i++) {
		ret = regmap_write(p->map, MT_REG(phy_reg[i]), values[i]);
		if (!ret)
			ret = regmap_read(p->map, MT_REG(phy_reg[i]), &v);
		if (ret || v != values[i])
			result = ret ?: -EIO;
	}
	return result;
}

static void forget_caps(struct mt_pd *p)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(p->caps); i++)
		WRITE_ONCE(p->caps[i], 0);
	WRITE_ONCE(p->pps, false);
}

/* Stock mt6379_protocol_reset pulses only the PD logic, with RX off. */
static int reset_pd_logic(struct mt_pd *p)
{
	unsigned int control, check;
	int ret;

	ret = regmap_read(p->map, MT_REG(0x89), &control);
	if (ret)
		return ret;
	if (!(control & BIT(1)))
		return -EBUSY;
	ret = regmap_write(p->map, MT_REG(0x89), control & ~BIT(1));
	udelay(20);
	if (regmap_write(p->map, MT_REG(0x89), control))
		return -EIO;
	if (ret)
		return ret;
	ret = regmap_read(p->map, MT_REG(0x89), &check);
	return ret ?: (check == control ? 0 : -EIO);
}

static int check_reset_status(struct mt_pd *p)
{
	unsigned int status;
	int ret;

	ret = regmap_read(p->map, MT_REG(TCPC_FAULT_STATUS), &status);
	if (ret || !status)
		return ret;
	/* Only acknowledge the documented W1C reset bit, never other faults. */
	if (status != TCPC_FAULT_STATUS_ALL_REG_RST_TO_DEFAULT)
		return -EIO;
	ret = regmap_write(p->map, MT_REG(TCPC_FAULT_STATUS),
			   TCPC_FAULT_STATUS_ALL_REG_RST_TO_DEFAULT);
	if (ret)
		return ret;
	ret = regmap_read(p->map, MT_REG(TCPC_FAULT_STATUS), &status);
	return ret ?: (status ? -EIO : 0);
}

static int init_port(struct tcpc_dev *t)
{
	struct mt_pd *p = to_pd(t);
	unsigned int val;
	int ret;
	__le16 pending;

	forget_caps(p);
	atomic_set(&p->tx_pending, MT_TX_NONE);
	ret = regmap_read_poll_timeout(p->map, MT_REG(TCPC_POWER_STATUS), val,
				       !(val & TCPC_POWER_STATUS_UNINIT), 1000, 200000);
	if (ret)
		return ret;
	/* Preserve the boot TCPCI alert mask. Some controllers suppress
	 * latching TX and RX events when the matching alert is masked.
	 */
	ret = regmap_write(p->map, MT_REG(TCPC_RX_DETECT), 0);
	if (ret)
		return ret;
	ret = reset_pd_logic(p);
	if (ret)
		return ret;
	ret = regmap_write(p->map, MT_REG(TCPC_POWER_STATUS_MASK),
			   TCPC_POWER_STATUS_VBUS_PRES);
	if (ret)
		return ret;
	ret = regmap_bulk_read(p->map, MT_REG(TCPC_ALERT), &pending, 2);
	if (ret)
		return ret;
	ret = check_reset_status(p);
	if (ret)
		return ret;
	ret = regmap_bulk_write(p->map, MT_REG(TCPC_ALERT), &pending, 2);
	if (ret)
		return ret;
	ret = regmap_read(p->map, MT_REG(TCPC_FAULT_STATUS), &val);
	return ret ?: (val ? -EIO : 0);
}

static int default_current(struct tcpc_dev *t)
{
	return 500;
}

static int vbus(struct tcpc_dev *t)
{
	unsigned int v;
	int ret = regmap_read(to_pd(t)->map, MT_REG(TCPC_POWER_STATUS), &v);

	return ret ?: !!(v & TCPC_POWER_STATUS_VBUS_PRES);
}

static int set_cc(struct tcpc_dev *t, enum typec_cc_status cc)
{
	struct mt_pd *p = to_pd(t);
	int ret;

	if (cc != TYPEC_CC_RD && cc != TYPEC_CC_OPEN)
		return -EOPNOTSUPP;
	ret = regmap_write(p->map, MT_REG(TCPC_ROLE_CTRL),
			   cc == TYPEC_CC_RD ? 0x0a : 0x0f);
	if (!ret && cc == TYPEC_CC_RD)
		atomic_set(&p->resample, 1);
	return ret;
}

static int get_cc(struct tcpc_dev *t, enum typec_cc_status *a, enum typec_cc_status *b)
{
	unsigned int v;
	int ret = regmap_read(to_pd(t)->map, MT_REG(TCPC_CC_STATUS), &v);

	if (ret)
		return ret;
	if (v & TCPC_CC_STATUS_TOGGLING)
		v = 0;
	*a = tcpci_to_typec_cc(FIELD_GET(TCPC_CC_STATUS_CC1, v), true);
	*b = tcpci_to_typec_cc(FIELD_GET(TCPC_CC_STATUS_CC2, v), true);
	return 0;
}

static int orient(struct tcpc_dev *t, enum typec_cc_polarity pol)
{
	return regmap_update_bits(to_pd(t)->map, MT_REG(TCPC_TCPC_CTRL),
				  TCPC_TCPC_CTRL_ORIENTATION, pol == TYPEC_POLARITY_CC2);
}

static int vconn(struct tcpc_dev *t, bool enable)
{
	return enable ? -EOPNOTSUPP : regmap_clear_bits(to_pd(t)->map,
			MT_REG(TCPC_POWER_CTRL), TCPC_POWER_CTRL_VCONN_ENABLE);
}

static int set_vbus(struct tcpc_dev *t, bool source, bool sink)
{
	if (source)
		return -EOPNOTSUPP;
	if (!sink) {
		forget_caps(to_pd(t));
		return apply_limit(to_pd(t), 100);
	}
	return 0;
}

static int roles(struct tcpc_dev *t, bool attached, enum typec_role power,
		 enum typec_data_role data)
{
	if (attached && (power != TYPEC_SINK || data != TYPEC_DEVICE))
		return -EOPNOTSUPP;
	return regmap_write(to_pd(t)->map, MT_REG(TCPC_MSG_HDR_INFO),
			    FIELD_PREP(TCPC_MSG_HDR_INFO_REV, PD_REV20));
}

static int rx_enable(struct tcpc_dev *t, bool on)
{
	return regmap_write(to_pd(t)->map, MT_REG(TCPC_RX_DETECT),
			    on ? TCPC_RX_DETECT_SOP | TCPC_RX_DETECT_HARD_RESET : 0);
}

/* MT6993 SPMI PMIF supports 1..4 bytes per transaction. */
static int pd_bulk_read(struct regmap *map, unsigned int reg, u8 *buf, unsigned int len)
{
	unsigned int pos = 0;

	while (pos < len) {
		unsigned int chunk = min_t(unsigned int, len - pos, 4);
		int ret = regmap_bulk_read(map, reg + pos, buf + pos, chunk);

		if (ret)
			return ret;
		pos += chunk;
	}
	return 0;
}

static int pd_bulk_write(struct regmap *map, unsigned int reg, const u8 *buf, unsigned int len)
{
	unsigned int pos = 0;

	while (pos < len) {
		unsigned int chunk = min_t(unsigned int, len - pos, 4);
		int ret = regmap_bulk_write(map, reg + pos, buf + pos, chunk);

		if (ret)
			return ret;
		pos += chunk;
	}
	return 0;
}

static int transmit(struct tcpc_dev *t, enum tcpm_transmit_type type,
		    const struct pd_message *msg, unsigned int rev)
{
	struct mt_pd *p = to_pd(t);
	u8 buf[31];
	unsigned int hdr, n;
	int ret;

	if (READ_ONCE(p->failed))
		return -EIO;
	if (type == TCPC_TX_HARD_RESET) {
		atomic_set(&p->tx_pending, MT_TX_HARD_RESET);
		ret = regmap_write(p->map, MT_REG(TCPC_TRANSMIT), type);
		if (ret)
			atomic_set(&p->tx_pending, MT_TX_NONE);
		return ret;
	}
	if (type != TCPC_TX_SOP || !msg)
		return -EOPNOTSUPP;
	hdr = le16_to_cpu(msg->header);
	n = pd_header_cnt(hdr);
	if (hdr & BIT(15))
		return -EOPNOTSUPP;
	if (n && pd_header_type(hdr) == PD_DATA_REQUEST &&
	    (n != 1 || !valid_request(le32_to_cpu(msg->payload[0]), p->caps)))
		return -EINVAL;
	if (n && pd_header_type(hdr) == PD_DATA_REQUEST)
		WRITE_ONCE(p->pps, is_pps(p->caps[(le32_to_cpu(msg->payload[0]) >> 28) - 1]));
	buf[0] = 2 + 4 * n;
	put_unaligned_le16(hdr, buf + 1);
	memcpy(buf + 3, msg->payload, 4 * n);
	ret = pd_bulk_write(p->map, MT_REG(TCPC_TX_BYTE_CNT), buf, buf[0] + 1);
	if (ret)
		return ret;
	atomic_set(&p->tx_pending, MT_TX_SOP);
	ret = regmap_write(p->map, MT_REG(TCPC_TRANSMIT),
			   FIELD_PREP(TCPC_TRANSMIT_RETRY, rev > PD_REV20 ? 2 : 3));
	if (ret)
		atomic_set(&p->tx_pending, MT_TX_NONE);
	return ret;
}

/*
 * Per TCPCI spec Table 4-11, a completed Hard Reset transmit asserts both
 * TX_SUCCESS (bit 6) and TX_FAILED (bit 4) simultaneously (0x0050).
 * Treat 0x0050 as TCPC_TX_SUCCESS only when a Hard Reset was pending;
 * for SOP transmits, preserve genuine failure/discard precedence.
 */
static int classify_tx_alert(u16 status, int pending, enum tcpm_transmit_status *out)
{
	u16 tx = status & (TCPC_ALERT_TX_SUCCESS | TCPC_ALERT_TX_DISCARDED |
			   TCPC_ALERT_TX_FAILED);

	if (!tx)
		return 0;
	if (pending == MT_TX_HARD_RESET &&
	    tx == (TCPC_ALERT_TX_SUCCESS | TCPC_ALERT_TX_FAILED)) {
		*out = TCPC_TX_SUCCESS;
		return 1;
	}
	if (tx & TCPC_ALERT_TX_FAILED)
		*out = TCPC_TX_FAILED;
	else if (tx & TCPC_ALERT_TX_DISCARDED)
		*out = TCPC_TX_DISCARDED;
	else
		*out = TCPC_TX_SUCCESS;
	return 1;
}

static int receive(struct mt_pd *p)
{
	struct pd_message msg = {};
	u8 buf[32];
	unsigned int hdr, i;
	int ret;

	/* Read byte count, frame type and 2-byte PD header first (4 bytes). */
	ret = pd_bulk_read(p->map, MT_REG(TCPC_RX_BYTE_CNT), buf, 4);
	if (ret)
		return ret;
	hdr = get_unaligned_le16(buf + 2);
	if (!valid_rx(buf[0], buf[1], hdr))
		return -EBADMSG;
	if (buf[0] > 3) {
		ret = pd_bulk_read(p->map, MT_REG(TCPC_RX_BYTE_CNT + 4),
				   buf + 4, buf[0] - 3);
		if (ret)
			return ret;
	}
	msg.header = cpu_to_le16(hdr);
	memcpy(msg.payload, buf + 4, buf[0] - 3);
	if (pd_header_cnt(hdr) && pd_header_type(hdr) == PD_DATA_SOURCE_CAP)
		for (i = 0; i < 7; i++)
			WRITE_ONCE(p->caps[i], i < pd_header_cnt(hdr) ?
				   le32_to_cpu(msg.payload[i]) : 0);
	tcpm_pd_receive(p->port, &msg, TCPC_TX_SOP);
	return 0;
}

static int poll_alert(struct mt_pd *p)
{
	__le16 raw;
	u16 status;
	int ret;

	ret = regmap_bulk_read(p->map, MT_REG(TCPC_ALERT), &raw, 2);
	if (ret || !raw)
		return ret;
	status = le16_to_cpu(raw);
	dev_dbg_ratelimited(p->dev, "TCPCI alert %04x\n", status);
	if (status & (TCPC_ALERT_FAULT | TCPC_ALERT_RX_BUF_OVF))
		return -EIO;
	if (status & TCPC_ALERT_RX_HARD_RST) {
		forget_caps(p);
		atomic_set(&p->tx_pending, MT_TX_NONE);
		ret = apply_limit(p, 100);
		if (ret)
			return ret;
		tcpm_pd_hard_reset(p->port);
	} else if (status & TCPC_ALERT_RX_STATUS) {
		ret = receive(p);
		if (ret == -EBADMSG)
			forget_caps(p);
		else if (ret)
			return ret;
	}
	ret = regmap_bulk_write(p->map, MT_REG(TCPC_ALERT), &raw, 2);
	if (ret)
		return ret;
	if (status & TCPC_ALERT_CC_STATUS)
		tcpm_cc_change(p->port);
	if (status & (TCPC_ALERT_POWER_STATUS | TCPC_ALERT_VBUS_DISCNCT))
		tcpm_vbus_change(p->port);
	if (status & (TCPC_ALERT_TX_SUCCESS | TCPC_ALERT_TX_DISCARDED |
		      TCPC_ALERT_TX_FAILED)) {
		enum tcpm_transmit_status tx_status;
		int pending = atomic_xchg(&p->tx_pending, MT_TX_NONE);

		if (classify_tx_alert(status, pending, &tx_status))
			tcpm_pd_transmit_complete(p->port, tx_status);
	}
	return 0;
}

static int poll_thread(void *arg)
{
	struct mt_pd *p = arg;
	int ret;
	u8 old_cc = 0, old_vbus = 0, pins[2];
	unsigned long next = jiffies;

	while (!kthread_should_stop()) {
		ret = poll_alert(p);
		/* A cable present through PORT_RESET may never produce a CC edge. */
		if (!ret && time_after_eq(jiffies, next)) {
			next = jiffies + msecs_to_jiffies(20);
			ret = regmap_bulk_read(p->map, MT_REG(TCPC_CC_STATUS), pins, 2);
			if (!ret) {
				if (atomic_xchg(&p->resample, 0) || pins[0] != old_cc)
					tcpm_cc_change(p->port);
				if ((old_vbus ^ pins[1]) & TCPC_POWER_STATUS_VBUS_PRES)
					tcpm_vbus_change(p->port);
				old_cc = pins[0];
				old_vbus = pins[1];
			}
		}
		if (ret) {
			WRITE_ONCE(p->failed, true);
			rx_enable(&p->tcpc, false);
			dev_err(p->dev, "TCPC error %d, fallback result %d\n",
				ret, apply_limit(p, 100));
			break;
		}
		usleep_range(1500, 2200);
	}
	/* The owner retains the task until kthread_stop(). */
	while (!kthread_should_stop())
		msleep_interruptible(100);
	return 0;
}

static void release_policy(void *arg)
{
	struct mt_pd *p = arg;
	int ret;

	/* Restore the boot-time sink and hand current control back to CC. */
	ret = rx_enable(&p->tcpc, false);
	ret |= regmap_write(p->map, MT_REG(0x8f), p->saved_mode);
	ret |= configure_phy(p, p->saved_phy);
	ret |= regmap_write(p->map, MT_REG(TCPC_MSG_HDR_INFO), p->hdr);
	ret |= regmap_write(p->map, MT_REG(TCPC_TCPC_CTRL), p->ctrl[0]);
	ret |= regmap_write(p->map, MT_REG(TCPC_ROLE_CTRL), p->ctrl[1]);
	ret |= regmap_write(p->map, MT_REG(TCPC_POWER_STATUS_MASK), p->masks[2]);
	if (ret)
		dev_err(p->dev, "TCPC restore incomplete, reboot required\n");
	pd2502_tcpm_release(p->usb);
}

static void release_usb(void *arg)
{
	power_supply_put(arg);
}

static void stop_port(struct platform_device *pdev)
{
	struct mt_pd *p = platform_get_drvdata(pdev);

	if (!p->port)
		return;
	if (p->thread)
		kthread_stop(p->thread);
	tcpm_unregister_port(p->port);
	p->port = NULL;
	rx_enable(&p->tcpc, false);
	apply_limit(p, 100);
	fwnode_handle_put(p->tcpc.fwnode);
}

static int probe_pd(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt_pd *p;
	struct fwnode_handle *node;
	unsigned int reg, i;
	u32 pdo[2] = {};
	int npdo;
	u8 id[4];
	int ret;

	if (!of_machine_is_compatible("vivo,pd2502"))
		return -ENODEV;
	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;
	mutex_init(&p->input_lock);
	p->map = dev_get_regmap(dev->parent, NULL);
	if (!p->map)
		return -EPROBE_DEFER;
	ret = regmap_bulk_read(p->map, MT_REG(TCPC_VENDOR_ID), id, 4);
	if (ret)
		return ret;
	if (get_unaligned_le16(id) != 0x29cf || get_unaligned_le16(id + 2) != 0x6379)
		return -ENODEV;
	p->usb = power_supply_get_by_name("mt6379-usb");
	if (!p->usb)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(dev, release_usb, p->usb);
	if (ret)
		return ret;
	if (p->usb->dev.parent->parent != dev->parent)
		return -EINVAL;
	if (!device_link_add(dev, p->usb->dev.parent, DL_FLAG_AUTOREMOVE_CONSUMER))
		return -ENODEV;
	ret = regmap_bulk_read(p->map, MT_REG(TCPC_ALERT_MASK), p->masks, 3);
	if (ret)
		return ret;
	ret = regmap_bulk_read(p->map, MT_REG(TCPC_TCPC_CTRL), p->ctrl, 4);
	if (ret)
		return ret;
	ret = regmap_read(p->map, MT_REG(TCPC_MSG_HDR_INFO), &reg);
	if (ret)
		return ret;
	p->hdr = reg;
	ret = regmap_read(p->map, MT_REG(TCPC_RX_DETECT), &reg);
	if (ret)
		return ret;
	if (reg || p->ctrl[1] != 0x0a || (p->ctrl[3] & TCPC_POWER_CTRL_VCONN_ENABLE))
		return -EBUSY;
	for (i = 0; i < ARRAY_SIZE(phy_reg); i++) {
		ret = regmap_read(p->map, MT_REG(phy_reg[i]), &reg);
		if (ret)
			return ret;
		p->saved_phy[i] = reg;
	}
	ret = regmap_read(p->map, MT_REG(0x8f), &reg);
	if (ret)
		return ret;
	p->saved_mode = reg;
	node = device_get_named_child_node(dev, "connector");
	if (!node)
		return -EINVAL;
	ret = -EINVAL;
	npdo = fwnode_property_count_u32(node, "sink-pdos");
	if (device_get_child_node_count(dev) != 1 ||
	    fwnode_get_child_node_count(node) ||
	    npdo < 1 || npdo > 2 ||
	    fwnode_property_read_u32_array(node, "sink-pdos", pdo, npdo) ||
	    pdo[0] != PD2502_SINK_PDO || (npdo == 2 && pdo[1] != PD2502_SINK_PDO_9V) ||
	    fwnode_property_match_string(node, "power-role", "sink") != 0 ||
	    fwnode_property_match_string(node, "data-role", "device") != 0 ||
	    fwnode_property_present(node, "source-pdos"))
		goto put_node;

	p->tcpc = (struct tcpc_dev) {
		.fwnode = node, .init = init_port, .get_vbus = vbus,
		.get_current_limit = default_current,
		.set_cc = set_cc, .get_cc = get_cc, .set_polarity = orient,
		.set_vconn = vconn, .set_vbus = set_vbus, .set_current_limit = limit,
		.set_pd_rx = rx_enable, .set_roles = roles, .pd_transmit = transmit,
	};
	platform_set_drvdata(pdev, p);
	ret = pd2502_tcpm_claim(p->usb);
	if (ret)
		goto put_node;
	ret = devm_add_action_or_reset(dev, release_policy, p);
	if (ret)
		goto put_node;
	ret = configure_phy(p, phy_value);
	if (ret)
		goto put_node;
	/* Match the three MT6379 mode-control updates in Vivo's init. */
	ret = regmap_set_bits(p->map, MT_REG(0x8f), BIT(7));
	if (!ret)
		ret = regmap_update_bits(p->map, MT_REG(0x8f), 0xf, 8);
	if (!ret)
		ret = regmap_set_bits(p->map, MT_REG(0x8f), BIT(5));
	if (ret)
		goto put_node;
	p->port = tcpm_register_port(dev, &p->tcpc);
	if (IS_ERR(p->port)) {
		ret = PTR_ERR(p->port);
		rx_enable(&p->tcpc, false);
		apply_limit(p, 100);
		goto put_node;
	}
	p->thread = kthread_run(poll_thread, p, "mt6379-pd");
	if (IS_ERR(p->thread)) {
		ret = PTR_ERR(p->thread);
		p->thread = NULL;
		stop_port(pdev);
		return ret;
	}
	return 0;
put_node:
	fwnode_handle_put(node);
	return ret;
}

/* Polling cannot service PD during suspend. Do not leave an active contract. */
static int pd_suspend(struct device *dev)
{
	return -EBUSY;
}

static DEFINE_SIMPLE_DEV_PM_OPS(pd_pm, pd_suspend, NULL);

static const struct of_device_id pd_ids[] = {
	{ .compatible = "vivo,pd2502-mt6379-tcpc" }, {}
};
MODULE_DEVICE_TABLE(of, pd_ids);

static struct platform_driver pd_driver = {
	.driver = { .name = "pd2502-mt6379-pd", .of_match_table = pd_ids,
		    .pm = pm_sleep_ptr(&pd_pm) },
	.probe = probe_pd,
	.remove = stop_port,
	.shutdown = stop_port,
};
module_platform_driver(pd_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental PD2502 MT6379 fixed 5 V and 9 V USB PD sink");
