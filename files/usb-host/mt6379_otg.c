// SPDX-License-Identifier: GPL-2.0-only
/*
 * PD2502 USB-C power source: supplies 5 V to a plugged-in USB device through the
 * MT6379 boost and puts the USB controller in host mode while it is there.
 *
 * The port rests as a sink (Rd). While nothing is plugged in it shows Rp for a
 * moment now and then to look for a device. No USB PD, no VCONN.
 */
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/usb/role.h>
#include <linux/usb/tcpci.h>
#include <linux/workqueue.h>

#define TC(r)			(0x400 + (r))
#define ROLE_RD			0x0a	/* Rd on both pins */
#define ROLE_RP			0x05	/* default-current Rp on both pins */
#define TC_CLOCK		TC(0x8f)
#define CLOCK_ON		0xb8	/* vivo's value; without it the pins are only read while VBUS is there */
#define CC_RD			2	/* pin state seen by a source */

#define REG_CHG_TOP2		0x108
#define OTG_EN			BIT(0)
#define REG_OTG_CV		0x11d	/* 4350 mV + 25 mV per step */
#define OTG_CV_5150		0x20
#define REG_OTG_C		0x11e
#define OTG_CC_MASK		0x07	/* 500 mA + 300 mA per step */

#define IDLE_MS			700
#define ACTIVE_MS		200

static unsigned int current_step = 1;
module_param(current_step, uint, 0444);
MODULE_PARM_DESC(current_step, "output limit: 500 mA + 300 mA per step, at most 3");

struct otg {
	struct device *dev;
	struct regmap *map;
	struct power_supply *usb;
	struct usb_role_switch *role;
	struct delayed_work work;
	unsigned int cv, cc, clock;	/* values to put back */
	bool active;
	bool blocked;		/* failed; wait until the plug is pulled */
	int open_count;
};

static int vbus_mv(struct otg *o)
{
	union power_supply_propval v;

	if (power_supply_get_property(o->usb, POWER_SUPPLY_PROP_VOLTAGE_NOW, &v))
		return -EIO;
	return v.intval / 1000;
}

static bool vbus_present(struct otg *o)
{
	unsigned int v;

	return regmap_read(o->map, TC(TCPC_POWER_STATUS), &v) ||
	       (v & TCPC_POWER_STATUS_VBUS_PRES);
}

/* 1: a device pulls exactly one pin down, 0: no device, negative: error */
static int device_there(struct otg *o)
{
	unsigned int v;
	int ret = regmap_read(o->map, TC(TCPC_CC_STATUS), &v);

	if (ret)
		return ret;
	return ((v & 3) == CC_RD) != (((v >> 2) & 3) == CC_RD);
}

static void set_role(struct otg *o, unsigned int role)
{
	if (regmap_write(o->map, TC(TCPC_ROLE_CTRL), role))
		dev_err(o->dev, "cannot set the plug role\n");
}

static int output_off(struct otg *o)
{
	int ret = regmap_clear_bits(o->map, REG_CHG_TOP2, OTG_EN);

	ret = regmap_write(o->map, REG_OTG_CV, o->cv) ?: ret;
	ret = regmap_update_bits(o->map, REG_OTG_C, OTG_CC_MASK, o->cc) ?: ret;
	if (ret)
		dev_err(o->dev, "5 V output may still be on: %d\n", ret);
	return ret;
}

static int output_on(struct otg *o)
{
	int ret, mv, i;

	ret = regmap_write(o->map, REG_OTG_CV, OTG_CV_5150);
	if (!ret)
		ret = regmap_update_bits(o->map, REG_OTG_C, OTG_CC_MASK, current_step);
	/* A charger may have been plugged in meanwhile. */
	if (!ret && vbus_present(o))
		ret = -EBUSY;
	if (!ret)
		ret = regmap_set_bits(o->map, REG_CHG_TOP2, OTG_EN);
	for (i = 0, mv = 0; !ret && i < 10; i++) {
		msleep(20);
		mv = vbus_mv(o);
		if (mv > 4700)
			break;
	}
	if (!ret && (mv < 4700 || mv > 5500))
		ret = -EIO;
	dev_info(o->dev, "5 V output: %d mV, result %d\n", mv, ret);
	if (ret)
		output_off(o);
	return ret;
}

static void detach(struct otg *o, const char *why)
{
	int i;

	dev_info(o->dev, "output off: %s\n", why);
	usb_role_switch_set_role(o->role, USB_ROLE_DEVICE);
	output_off(o);
	for (i = 0; i < 25 && vbus_present(o); i++)
		msleep(20);
	set_role(o, ROLE_RD);
	o->active = false;
}

static void look(struct otg *o)
{
	unsigned int role, rx, cc;
	int i, there;

	/* Leave the port alone while it is powered or USB PD is using it. */
	if (vbus_present(o) ||
	    regmap_read(o->map, TC(TCPC_ROLE_CTRL), &role) || role != ROLE_RD ||
	    regmap_read(o->map, TC(TCPC_RX_DETECT), &rx) || rx ||
	    regmap_read(o->map, TC(TCPC_CC_STATUS), &cc) || (cc & 0x0f)) {
		o->blocked = false;
		return;
	}
	set_role(o, ROLE_RP);
	msleep(25);
	there = device_there(o);
	if (there != 1)
		o->blocked = false;
	if (there == 1 && !o->blocked) {
		for (i = 0; i < 8 && there == 1; i++) {
			msleep(20);
			there = device_there(o);
		}
		if (there == 1 && !vbus_present(o)) {
			if (!output_on(o)) {
				o->active = true;
				o->open_count = 0;
				usb_role_switch_set_role(o->role, USB_ROLE_HOST);
				return;
			}
			o->blocked = true;
		}
	}
	set_role(o, ROLE_RD);
}

static void otg_work(struct work_struct *work)
{
	struct otg *o = container_of(to_delayed_work(work), struct otg, work);

	if (!o->active) {
		look(o);
	} else {
		int mv = vbus_mv(o);

		o->open_count = device_there(o) == 1 ? 0 : o->open_count + 1;
		if (o->open_count >= 2) {
			detach(o, "unplugged");
		} else if (mv < 4300 || mv > 5700) {
			o->blocked = true;
			detach(o, "voltage out of range (overload?)");
		}
	}
	queue_delayed_work(system_freezable_wq, &o->work,
			   msecs_to_jiffies(o->active ? ACTIVE_MS : IDLE_MS));
}

static int otg_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct fwnode_handle *ctrl;
	struct otg *o;
	unsigned int v;
	u8 id[4];
	int ret;

	if (current_step > 3)
		return -EINVAL;
	o = devm_kzalloc(dev, sizeof(*o), GFP_KERNEL);
	if (!o)
		return -ENOMEM;
	o->dev = dev;
	o->map = dev_get_regmap(dev->parent, NULL);
	if (!o->map)
		return -EPROBE_DEFER;
	ret = regmap_bulk_read(o->map, TC(TCPC_VENDOR_ID), id, 4);
	if (ret)
		return ret;
	if (id[0] != 0xcf || id[1] != 0x29 || id[2] != 0x79 || id[3] != 0x63)
		return -ENODEV;
	ret = regmap_read(o->map, REG_CHG_TOP2, &v);
	if (ret)
		return ret;
	if (v & OTG_EN)
		return -EBUSY;
	ret = regmap_read(o->map, REG_OTG_CV, &o->cv) ?:
	      regmap_read(o->map, REG_OTG_C, &o->cc);
	if (ret)
		return ret;
	o->cc &= OTG_CC_MASK;
	ret = regmap_read(o->map, TC_CLOCK, &o->clock);
	if (ret)
		return ret;

	ctrl = fwnode_find_reference(dev_fwnode(dev), "usb-controller", 0);
	if (IS_ERR(ctrl))
		return PTR_ERR(ctrl);
	o->role = usb_role_switch_find_by_fwnode(ctrl);
	fwnode_handle_put(ctrl);
	if (IS_ERR_OR_NULL(o->role))
		return dev_err_probe(dev, -EPROBE_DEFER, "USB controller not ready\n");
	o->usb = power_supply_get_by_name("mt6379-usb");
	if (!o->usb) {
		usb_role_switch_put(o->role);
		return -EPROBE_DEFER;
	}
	platform_set_drvdata(pdev, o);
	ret = regmap_write(o->map, TC_CLOCK, CLOCK_ON);
	if (ret) {
		power_supply_put(o->usb);
		usb_role_switch_put(o->role);
		return ret;
	}
	INIT_DELAYED_WORK(&o->work, otg_work);
	queue_delayed_work(system_freezable_wq, &o->work, 0);
	return 0;
}

static void otg_stop(struct platform_device *pdev)
{
	struct otg *o = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&o->work);
	if (o->active)
		detach(o, "driver stopped");
	regmap_write(o->map, TC_CLOCK, o->clock);
}

static void otg_remove(struct platform_device *pdev)
{
	struct otg *o = platform_get_drvdata(pdev);

	otg_stop(pdev);
	power_supply_put(o->usb);
	usb_role_switch_put(o->role);
}

/* The worker is frozen by now, and always leaves the port as a sink when idle. */
static int otg_suspend(struct device *dev)
{
	struct otg *o = dev_get_drvdata(dev);

	return o->active ? -EBUSY : regmap_write(o->map, TC_CLOCK, o->clock);
}

static int otg_resume(struct device *dev)
{
	struct otg *o = dev_get_drvdata(dev);

	return regmap_write(o->map, TC_CLOCK, CLOCK_ON);
}
static DEFINE_SIMPLE_DEV_PM_OPS(otg_pm, otg_suspend, otg_resume);

static const struct of_device_id otg_ids[] = {
	{ .compatible = "vivo,pd2502-mt6379-otg" }, {}
};
MODULE_DEVICE_TABLE(of, otg_ids);

static struct platform_driver otg_driver = {
	.probe = otg_probe,
	.remove = otg_remove,
	.shutdown = otg_stop,
	.driver = {
		.name = "pd2502-otg",
		.of_match_table = otg_ids,
		.pm = pm_sleep_ptr(&otg_pm),
	},
};
module_platform_driver(otg_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("PD2502 MT6379 USB host power");
