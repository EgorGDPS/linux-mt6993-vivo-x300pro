// SPDX-License-Identifier: GPL-2.0
/*
 * Focus motors of the vivo X300 Pro cameras: DW9827C, DW9800K, AK7316 and AW8601.
 *
 * The motor has power while the sensor that refers to it with "lens-focus" is running.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/unaligned.h>
#include <media/v4l2-async.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-subdev.h>

#define LENS_REG_HALL	0x84
#define LENS_MAX_CMDS	5

struct lens_cmd {
	u8 reg;
	u8 val;
	u16 delay_us;
};

struct lens_info {
	const char *name;
	struct lens_cmd start[LENS_MAX_CMDS];
	struct lens_cmd stop[LENS_MAX_CMDS];
	u8 num_start;
	u8 num_stop;
	u8 pos_reg;
	u8 shift;	/* the position is at the top of its 16 bits */
	u16 max;
	u16 def;
	u16 step;	/* largest step when power goes on and off */
	bool hall;	/* reports where the lens is */
	bool wake_first;	/* ... only when awake, and takes no position before */
};

struct pd2502_lens {
	struct i2c_client *client;
	const struct lens_info *info;
	struct regulator_bulk_data supplies[4];
	struct v4l2_subdev sd;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *focus;
	struct device_link *link;
	int rest;	/* where the lens lies without power */
	int pos;
	bool dead;	/* did not start this time */
};

static int lens_run(struct pd2502_lens *l, const struct lens_cmd *cmd, int count)
{
	for (; count--; cmd++) {
		int ret = i2c_smbus_write_byte_data(l->client, cmd->reg, cmd->val);

		if (ret)
			return ret;
		fsleep(cmd->delay_us);
	}
	return 0;
}

static int lens_write_pos(struct pd2502_lens *l, int pos)
{
	int ret = i2c_smbus_write_word_swapped(l->client, l->info->pos_reg, pos << l->info->shift);

	if (!ret)
		l->pos = pos;
	return ret;
}

/* Small steps, so that the lens does not hit its stop with a click. */
static int lens_move_slowly(struct pd2502_lens *l, int to)
{
	int ret;

	do {
		ret = lens_write_pos(l, clamp(to, l->pos - l->info->step, l->pos + l->info->step));
		if (ret)
			return ret;
		usleep_range(5000, 5500);
	} while (l->pos != to);
	return 0;
}

static int lens_power_on(struct device *dev)
{
	struct pd2502_lens *l = container_of(dev_get_drvdata(dev), struct pd2502_lens, sd);
	int i, ret;

	/* One after the other, in the order of the vendor */
	for (i = 0; i < ARRAY_SIZE(l->supplies); i++) {
		ret = regulator_enable(l->supplies[i].consumer);
		if (ret) {
			regulator_bulk_disable(i, l->supplies);
			return ret;
		}
		usleep_range(1000, 1100);
	}
	usleep_range(10000, 11000);

	if (l->info->wake_first) {
		ret = lens_run(l, l->info->start, l->info->num_start);
		if (ret)
			goto err;
	}

	l->rest = 0;
	if (l->info->hall) {
		ret = i2c_smbus_read_word_swapped(l->client, LENS_REG_HALL);
		if (ret < 0)
			goto err;
		l->rest = ret >> l->info->shift;
	}
	l->pos = l->rest;

	/* The motor pulls as soon as it wakes up: let it start from where the lens is. */
	ret = lens_write_pos(l, l->pos);
	if (!ret && !l->info->wake_first)
		ret = lens_run(l, l->info->start, l->info->num_start);
	if (!ret)
		ret = lens_move_slowly(l, l->focus ? l->focus->cur.val : l->info->def);
	if (!ret)
		return 0;
err:
	regulator_bulk_disable(ARRAY_SIZE(l->supplies), l->supplies);
	return ret;
}

static int lens_power_off(struct device *dev)
{
	struct pd2502_lens *l = container_of(dev_get_drvdata(dev), struct pd2502_lens, sd);

	if (lens_move_slowly(l, l->rest) || lens_run(l, l->info->stop, l->info->num_stop))
		dev_warn(dev, "motor did not stop cleanly\n");
	regulator_bulk_disable(ARRAY_SIZE(l->supplies), l->supplies);
	return 0;
}

/* The sensor waits for this one: a picture without focus is better than none. */
static int lens_resume(struct device *dev)
{
	struct pd2502_lens *l = container_of(dev_get_drvdata(dev), struct pd2502_lens, sd);
	int ret = lens_power_on(dev);

	l->dead = ret;
	if (ret)
		dev_warn(dev, "motor did not start: %d\n", ret);
	return 0;
}

static int lens_suspend(struct device *dev)
{
	struct pd2502_lens *l = container_of(dev_get_drvdata(dev), struct pd2502_lens, sd);

	return l->dead ? 0 : lens_power_off(dev);
}

static int lens_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct pd2502_lens *l = container_of(ctrl->handler, struct pd2502_lens, ctrls);
	struct device *dev = &l->client->dev;
	int ret;

	/* Without power the value waits for the next start. */
	if (pm_runtime_get_if_active(dev) <= 0)
		return 0;
	ret = l->dead ? 0 : lens_write_pos(l, ctrl->val);
	pm_runtime_put(dev);
	return ret;
}

static const struct v4l2_ctrl_ops lens_ctrl_ops = {
	.s_ctrl = lens_set_ctrl,
};

static const struct v4l2_subdev_core_ops lens_core_ops = {
	.log_status = v4l2_ctrl_subdev_log_status,
};

static const struct v4l2_subdev_ops lens_ops = {
	.core = &lens_core_ops,
};

/* The sensor is on the same bus */
static struct device *lens_find_sensor(struct device *dev)
{
	device_for_each_child_node_scoped(dev->parent, node) {
		struct fwnode_handle *lens __free(fwnode_handle) =
			fwnode_find_reference(node, "lens-focus", 0);
		struct i2c_client *client;

		if (IS_ERR(lens) || lens != dev_fwnode(dev))
			continue;
		client = i2c_find_device_by_fwnode(node);
		return client ? &client->dev : NULL;
	}
	return NULL;
}

static int lens_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct pd2502_lens *l;
	struct device *sensor;
	int ret;

	l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);
	if (!l)
		return -ENOMEM;
	l->client = client;
	l->info = device_get_match_data(dev);
	l->supplies[0].supply = "vana";
	l->supplies[1].supply = "vdig";
	l->supplies[2].supply = "vaf";
	l->supplies[3].supply = "vio";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(l->supplies), l->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "supplies\n");

	v4l2_i2c_subdev_init(&l->sd, client, &lens_ops);
	v4l2_i2c_subdev_set_name(&l->sd, client, l->info->name, NULL);
	l->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	l->sd.entity.function = MEDIA_ENT_F_LENS;

	/* See whether it answers */
	ret = lens_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "motor does not answer\n");
	dev_info(dev, "lens at rest: %d\n", l->rest);
	lens_power_off(dev);

	v4l2_ctrl_handler_init(&l->ctrls, 1);
	l->focus = v4l2_ctrl_new_std(&l->ctrls, &lens_ctrl_ops, V4L2_CID_FOCUS_ABSOLUTE,
				     0, l->info->max, 1, l->info->def);
	ret = l->ctrls.error;
	if (ret)
		goto err_ctrls;
	l->sd.ctrl_handler = &l->ctrls;
	ret = media_entity_pads_init(&l->sd.entity, 0, NULL);
	if (ret)
		goto err_ctrls;

	pm_runtime_enable(dev);
	sensor = lens_find_sensor(dev);
	if (sensor) {
		l->link = device_link_add(sensor, dev, DL_FLAG_STATELESS | DL_FLAG_PM_RUNTIME);
		put_device(sensor);
	}
	if (!l->link) {
		ret = dev_err_probe(dev, -ENODEV, "no sensor uses this lens\n");
		goto err_pm;
	}
	ret = v4l2_async_register_subdev(&l->sd);
	if (ret)
		goto err_link;
	return 0;

err_link:
	device_link_del(l->link);
err_pm:
	pm_runtime_disable(dev);
	media_entity_cleanup(&l->sd.entity);
err_ctrls:
	v4l2_ctrl_handler_free(&l->ctrls);
	return ret;
}

static void lens_remove(struct i2c_client *client)
{
	struct pd2502_lens *l = container_of(i2c_get_clientdata(client), struct pd2502_lens, sd);

	v4l2_async_unregister_subdev(&l->sd);
	device_link_del(l->link);
	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		lens_suspend(&client->dev);
	pm_runtime_set_suspended(&client->dev);
	media_entity_cleanup(&l->sd.entity);
	v4l2_ctrl_handler_free(&l->ctrls);
}

static DEFINE_RUNTIME_DEV_PM_OPS(lens_pm_ops, lens_suspend, lens_resume, NULL);

static const struct lens_info dw9827c_info = {
	.name = "dw9827c", .pos_reg = 0x00, .shift = 6, .max = 1023, .def = 687, .step = 100,
	.hall = true,
	.start = { { 0x02, 0x00, 3000 } }, .num_start = 1,
	.stop = { { 0x02, 0x40, 1000 } }, .num_stop = 1,
};

static const struct lens_info ak7316_info = {
	.name = "ak7316", .pos_reg = 0x00, .shift = 2, .max = 16383, .def = 1976, .step = 1600,
	.hall = true, .wake_first = true,
	.start = { { 0x02, 0x40, 2710 }, { 0x02, 0x00, 500 } }, .num_start = 2,
	.stop = { { 0x02, 0x20, 1000 } }, .num_stop = 1,
};

static const struct lens_info dw9800k_info = {
	.name = "dw9800k", .pos_reg = 0x03, .max = 1023, .def = 300, .step = 100,
	.start = { { 0x02, 0x02, 1000 }, { 0x06, 0x40, 1000 }, { 0x07, 0x68, 1000 } },
	.num_start = 3,
	.stop = { { 0x02, 0x01, 0 }, { 0x06, 0x00, 1000 } }, .num_stop = 2,
};

static const struct lens_info aw8601_info = {
	.name = "aw8601", .pos_reg = 0x03, .max = 1023, .def = 300, .step = 100,
	.start = { { 0x02, 0x01, 0 }, { 0x02, 0x00, 100 }, { 0x02, 0x02, 0 }, { 0x06, 0x40, 0 },
		   { 0x07, 0x60, 100 } }, .num_start = 5,
	.stop = { { 0x02, 0x01, 0 } }, .num_stop = 1,
};

static const struct of_device_id lens_of_match[] = {
	{ .compatible = "vivo,pd2502-dw9827c", .data = &dw9827c_info },
	{ .compatible = "vivo,pd2502-dw9800k", .data = &dw9800k_info },
	{ .compatible = "vivo,pd2502-ak7316", .data = &ak7316_info },
	{ .compatible = "vivo,pd2502-aw8601", .data = &aw8601_info },
	{ }
};
MODULE_DEVICE_TABLE(of, lens_of_match);

static struct i2c_driver lens_driver = {
	.driver = {
		.name = "pd2502-camera-lens",
		.of_match_table = lens_of_match,
		.pm = pm_ptr(&lens_pm_ops),
	},
	.probe = lens_probe,
	.remove = lens_remove,
};
module_i2c_driver(lens_driver);

MODULE_DESCRIPTION("Focus motors of the vivo X300 Pro cameras");
MODULE_LICENSE("GPL");
