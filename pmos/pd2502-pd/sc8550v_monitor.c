// SPDX-License-Identifier: GPL-2.0-only
/* Explicit DT binding only. Never scan an I2C bus or enable conversion. */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>

static ssize_t vbus_status_raw_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	int v = i2c_smbus_read_byte_data(to_i2c_client(dev), 0x06);

	return v < 0 ? v : sysfs_emit(buf, "0x%02x\n", v);
}
static DEVICE_ATTR_RO(vbus_status_raw);

static int monitor_probe(struct i2c_client *client)
{
	int id;

	if (!of_machine_is_compatible("vivo,pd2502") || client->addr != 0x66)
		return -ENODEV;
	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return -EOPNOTSUPP;
	/* Vivo cp_dev_list matches the low nibble at the DT cp-reg. */
	id = i2c_smbus_read_byte_data(client, 0x13);
	if (id < 0)
		return id;
	if ((id & 0x0f) != 0x02)
		return -ENODEV;
	return device_create_file(&client->dev, &dev_attr_vbus_status_raw);
}

static void monitor_remove(struct i2c_client *client)
{
	device_remove_file(&client->dev, &dev_attr_vbus_status_raw);
}

static const struct of_device_id monitor_ids[] = {
	{ .compatible = "vivo,pd2502-sc8550v-monitor" }, {}
};
MODULE_DEVICE_TABLE(of, monitor_ids);
static struct i2c_driver monitor_driver = {
	.driver = { .name = "sc8550v-monitor", .of_match_table = monitor_ids },
	.probe = monitor_probe,
	.remove = monitor_remove,
};
module_i2c_driver(monitor_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("PD2502 SC8550V read-only status monitor");
