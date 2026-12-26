// SPDX-License-Identifier: GPL-2.0
/*
 * Raw camera sensors without a public register list (S5KHP9, IMX09A).
 *
 * The start-up registers and the timing of one mode come from a firmware file, which
 * pmos/camera/sensor2cam.py makes from the phone's own Android files. Exposure, gain, frame length
 * and the test pattern are the same standard registers on all of them.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/unaligned.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#define REG_ID			0x0000
#define REG_STREAM		0x0100
#define REG_FLIP		0x0101
#define REG_EXPOSURE		0x0202
#define REG_GAIN		0x0204
#define REG_FRAME_LENGTH	0x0340
#define REG_TEST_PATTERN	0x0600
#define REG_SAMSUNG_START	0x6014	/* starts the sensor's own processor */

#define GAIN_ONE		32	/* unit of the gain control */

#define MAX_SUPPLIES		7

struct pd2502_sensor_info {
	const char *name;
	const char *firmware;
	u16 ids[2];
	const char *supplies[MAX_SUPPLIES];	/* in the order they go on */
	u8 flip;	/* the sensor is mounted turned (3) or behind a mirror (2) */
};

struct pd2502_sensor_file {
	__le32 magic;
	__le32 id;
	__le32 count;
	__le16 width, height;
	__le32 pixel_khz;
	__le32 line_length;
	__le32 frame_length;
	__le32 link_khz;		/* pixels on the link per ms */
	__le32 gain_type;		/* 0: Sony, 2: Samsung */
	__le32 gain_min, gain_max;	/* 1024 = 1 */
	__le32 exposure;		/* margin, minimum << 16 */
	__le32 flags;			/* colour order, 16-bit registers << 8 */
	__le16 regs[][2];
};

struct pd2502_sensor {
	struct i2c_client *client;
	const struct pd2502_sensor_info *info;
	const struct firmware *fw;
	const struct pd2502_sensor_file *file;
	struct clk *clk;
	struct gpio_desc *reset;
	struct regulator_bulk_data supplies[MAX_SUPPLIES];
	int num_supplies;

	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *exposure, *vblank;
	s64 link_freq;
	u32 code, width, height, margin, step;
	bool sony, wide;
};

static const u32 pd2502_codes[] = {
	MEDIA_BUS_FMT_SGRBG10_1X10, MEDIA_BUS_FMT_SRGGB10_1X10,
	MEDIA_BUS_FMT_SBGGR10_1X10, MEDIA_BUS_FMT_SGBRG10_1X10,
};

static const char * const pd2502_patterns[] = { "Disabled", "Solid colour", "Colour bars" };

static inline struct pd2502_sensor *to_sensor(struct v4l2_subdev *sd)
{
	return container_of(sd, struct pd2502_sensor, sd);
}

static int sensor_write(struct pd2502_sensor *s, u16 reg, u16 val, int bytes)
{
	u8 buf[4] = { reg >> 8, reg };
	int ret;

	if (bytes == 2)
		put_unaligned_be16(val, buf + 2);
	else
		buf[2] = val;
	ret = i2c_master_send(s->client, buf, 2 + bytes);
	if (ret == 2 + bytes)
		return 0;
	dev_err(&s->client->dev, "write %04x failed: %d\n", reg, ret);
	return ret < 0 ? ret : -EIO;
}

static int sensor_read16(struct pd2502_sensor *s, u16 reg)
{
	u8 addr[2] = { reg >> 8, reg }, val[2];
	struct i2c_msg msgs[2] = {
		{ .addr = s->client->addr, .len = 2, .buf = addr },
		{ .addr = s->client->addr, .flags = I2C_M_RD, .len = 2, .buf = val },
	};
	int ret = i2c_transfer(s->client->adapter, msgs, 2);

	if (ret != 2)
		return ret < 0 ? ret : -EIO;
	return get_unaligned_be16(val);
}

static int sensor_power_on(struct device *dev)
{
	struct pd2502_sensor *s = to_sensor(dev_get_drvdata(dev));
	int i, ret;

	for (i = 0; i < s->num_supplies; i++) {
		ret = regulator_enable(s->supplies[i].consumer);
		if (ret) {
			regulator_bulk_disable(i, s->supplies);
			return ret;
		}
	}
	usleep_range(2000, 3000);
	gpiod_set_value_cansleep(s->reset, 0);
	usleep_range(5000, 6000);
	ret = clk_prepare_enable(s->clk);
	if (ret) {
		gpiod_set_value_cansleep(s->reset, 1);
		regulator_bulk_disable(s->num_supplies, s->supplies);
		return ret;
	}
	usleep_range(10000, 11000);
	return 0;
}

static int sensor_power_off(struct device *dev)
{
	struct pd2502_sensor *s = to_sensor(dev_get_drvdata(dev));

	clk_disable_unprepare(s->clk);
	gpiod_set_value_cansleep(s->reset, 1);
	usleep_range(1000, 2000);
	return regulator_bulk_disable(s->num_supplies, s->supplies);
}

static int sensor_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct pd2502_sensor *s = container_of(ctrl->handler, struct pd2502_sensor, ctrls);
	int ret;

	if (ctrl->id == V4L2_CID_VBLANK) {
		s64 max = s->height + ctrl->val - s->margin;

		ret = __v4l2_ctrl_modify_range(s->exposure, s->exposure->minimum, max, s->step,
					       min(max, s->exposure->default_value));
		if (ret)
			return ret;
	}
	if (!pm_runtime_get_if_in_use(&s->client->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_VBLANK:
		ret = sensor_write(s, REG_FRAME_LENGTH, s->height + ctrl->val, 2);
		break;
	case V4L2_CID_EXPOSURE:
		ret = sensor_write(s, REG_EXPOSURE, ctrl->val, 2);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		ret = sensor_write(s, REG_GAIN, s->sony ? 16384 - 16384 * GAIN_ONE / ctrl->val : ctrl->val, 2);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = sensor_write(s, REG_TEST_PATTERN, ctrl->val, 2);
		break;
	default:
		ret = -EINVAL;
	}
	pm_runtime_put_autosuspend(&s->client->dev);
	return ret;
}

static const struct v4l2_ctrl_ops sensor_ctrl_ops = {
	.s_ctrl = sensor_set_ctrl,
};

static int sensor_enable_streams(struct v4l2_subdev *sd, struct v4l2_subdev_state *state, u32 pad, u64 streams)
{
	struct pd2502_sensor *s = to_sensor(sd);
	u32 i, count = le32_to_cpu(s->file->count);
	int ret;

	ret = pm_runtime_resume_and_get(&s->client->dev);
	if (ret)
		return ret;
	for (i = 0; i < count; i++) {
		u16 reg = le16_to_cpu(s->file->regs[i][0]), val = le16_to_cpu(s->file->regs[i][1]);

		if (reg == 0xffff) {
			fsleep(val);
			continue;
		}
		ret = sensor_write(s, reg, val, s->wide ? 2 : 1);
		if (ret)
			goto err;
		if (reg == REG_SAMSUNG_START && s->wide)
			usleep_range(10000, 11000);
	}
	ret = sensor_write(s, REG_FLIP, s->info->flip, 1);
	if (!ret)
		ret = __v4l2_ctrl_handler_setup(&s->ctrls);
	if (!ret)
		ret = sensor_write(s, REG_STREAM, 1, 1);
	if (!ret)
		return 0;
err:
	pm_runtime_put_autosuspend(&s->client->dev);
	return ret;
}

static int sensor_disable_streams(struct v4l2_subdev *sd, struct v4l2_subdev_state *state, u32 pad, u64 streams)
{
	struct pd2502_sensor *s = to_sensor(sd);
	int ret = sensor_write(s, REG_STREAM, 0, 1);

	msleep(40);	/* the running frame ends first */
	pm_runtime_put_autosuspend(&s->client->dev);
	return ret;
}

static int sensor_enum_mbus_code(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index)
		return -EINVAL;
	code->code = to_sensor(sd)->code;
	return 0;
}

static int sensor_enum_frame_size(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	struct pd2502_sensor *s = to_sensor(sd);

	if (fse->index || fse->code != s->code)
		return -EINVAL;
	fse->min_width = fse->max_width = s->width;
	fse->min_height = fse->max_height = s->height;
	return 0;
}

/* There is only one mode */
static int sensor_set_fmt(struct v4l2_subdev *sd, const struct v4l2_subdev_client_info *ci,
			  struct v4l2_subdev_state *state, struct v4l2_subdev_format *fmt)
{
	return v4l2_subdev_get_fmt(sd, state, fmt);
}

static int sensor_get_selection(struct v4l2_subdev *sd, const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state, struct v4l2_subdev_selection *sel)
{
	struct pd2502_sensor *s = to_sensor(sd);

	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r = (struct v4l2_rect){ .width = s->width, .height = s->height };
		return 0;
	}
	return -EINVAL;
}

static int sensor_init_state(struct v4l2_subdev *sd, struct v4l2_subdev_state *state)
{
	struct pd2502_sensor *s = to_sensor(sd);
	struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 0);

	*fmt = (struct v4l2_mbus_framefmt){
		.code = s->code, .width = s->width, .height = s->height, .field = V4L2_FIELD_NONE,
		.colorspace = V4L2_COLORSPACE_RAW, .quantization = V4L2_QUANTIZATION_FULL_RANGE,
		.xfer_func = V4L2_XFER_FUNC_NONE,
	};
	return 0;
}

static const struct v4l2_subdev_video_ops sensor_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops sensor_pad_ops = {
	.enum_mbus_code = sensor_enum_mbus_code,
	.enum_frame_size = sensor_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = sensor_set_fmt,
	.get_selection = sensor_get_selection,
	.enable_streams = sensor_enable_streams,
	.disable_streams = sensor_disable_streams,
};

static const struct v4l2_subdev_ops sensor_ops = {
	.video = &sensor_video_ops,
	.pad = &sensor_pad_ops,
};

static const struct v4l2_subdev_internal_ops sensor_internal_ops = {
	.init_state = sensor_init_state,
};

static int sensor_load(struct pd2502_sensor *s)
{
	struct device *dev = &s->client->dev;
	const struct pd2502_sensor_file *f;
	u32 count;
	int ret;

	ret = firmware_request_nowarn(&s->fw, s->info->firmware, dev);
	if (ret)
		return dev_err_probe(dev, ret, "no %s: make it with sensor2cam.py\n", s->info->firmware);
	f = s->file = (const void *)s->fw->data;
	count = s->fw->size < sizeof(*f) ? 0 : le32_to_cpu(f->count);
	if (!count || count > 65536 || s->fw->size != struct_size(f, regs, count) ||
	    memcmp(&f->magic, "CAM1", 4) || (le32_to_cpu(f->flags) & 0xff) >= ARRAY_SIZE(pd2502_codes) ||
	    (le32_to_cpu(f->id) != s->info->ids[0] && le32_to_cpu(f->id) != s->info->ids[1]) ||
	    le32_to_cpu(f->line_length) <= le16_to_cpu(f->width) ||
	    le32_to_cpu(f->frame_length) <= le16_to_cpu(f->height) ||
	    le32_to_cpu(f->gain_min) < 1024 || le32_to_cpu(f->gain_max) > 1024 * 1024) {
		release_firmware(s->fw);
		return dev_err_probe(dev, -EINVAL, "%s is not usable\n", s->info->firmware);
	}
	s->width = le16_to_cpu(f->width);
	s->height = le16_to_cpu(f->height);
	s->code = pd2502_codes[le32_to_cpu(f->flags) & 0xff];
	s->wide = le32_to_cpu(f->flags) & BIT(8);
	s->sony = !le32_to_cpu(f->gain_type);
	s->margin = le32_to_cpu(f->exposure) & 0xffff;
	s->step = s->sony ? 4 : 1;	/* lines, for exposure and frame length */
	/* C-PHY: 16 bits in 7 symbols on each of 3 trios; the frequency is half the symbol rate */
	s->link_freq = div_u64((u64)le32_to_cpu(f->link_khz) * 1000 * 10 * 7, 16 * 3 * 2);
	return 0;
}

static int sensor_init_ctrls(struct pd2502_sensor *s)
{
	const struct pd2502_sensor_file *f = s->file;
	struct v4l2_ctrl_handler *h = &s->ctrls;
	struct v4l2_fwnode_device_properties props;
	u32 frame = le32_to_cpu(f->frame_length), hblank = le32_to_cpu(f->line_length) - s->width;
	u32 gain = DIV_ROUND_UP(le32_to_cpu(f->gain_min) * GAIN_ONE, 1024);
	s64 rate = (s64)le32_to_cpu(f->pixel_khz) * 1000;
	struct v4l2_ctrl *ctrl;
	int ret;

	v4l2_ctrl_handler_init(h, 10);
	ctrl = v4l2_ctrl_new_int_menu(h, NULL, V4L2_CID_LINK_FREQ, 0, 0, &s->link_freq);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	v4l2_ctrl_new_std(h, NULL, V4L2_CID_PIXEL_RATE, rate, rate, 1, rate);
	ctrl = v4l2_ctrl_new_std(h, NULL, V4L2_CID_HBLANK, hblank, hblank, 1, hblank);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	s->exposure = v4l2_ctrl_new_std(h, &sensor_ctrl_ops, V4L2_CID_EXPOSURE, le32_to_cpu(f->exposure) >> 16,
					frame - s->margin, s->step, frame / 2);
	s->vblank = v4l2_ctrl_new_std(h, &sensor_ctrl_ops, V4L2_CID_VBLANK, frame - s->height,
				      0xfffc - s->height, s->step, frame - s->height);
	v4l2_ctrl_new_std(h, &sensor_ctrl_ops, V4L2_CID_ANALOGUE_GAIN, gain,
			  le32_to_cpu(f->gain_max) / 1024 * GAIN_ONE, 1, gain);
	v4l2_ctrl_new_std_menu_items(h, &sensor_ctrl_ops, V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(pd2502_patterns) - 1, 0, 0, pd2502_patterns);
	ret = v4l2_fwnode_device_parse(&s->client->dev, &props);
	if (!ret)
		ret = v4l2_ctrl_new_fwnode_properties(h, &sensor_ctrl_ops, &props);
	if (!ret)
		ret = h->error;
	if (ret)
		v4l2_ctrl_handler_free(h);
	return ret;
}

static int sensor_identify(struct pd2502_sensor *s)
{
	struct device *dev = &s->client->dev;
	int id = sensor_read16(s, s->sony ? 0x0016 : REG_ID);

	if (id < 0)
		return dev_err_probe(dev, id, "no answer\n");
	if (id != s->info->ids[0] && id != s->info->ids[1])
		return dev_err_probe(dev, -ENODEV, "unexpected sensor %04x\n", id);
	dev_info(dev, "%s, id %04x\n", s->info->name, id);
	return 0;
}

static int sensor_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct pd2502_sensor *s;
	int ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->client = client;
	s->info = device_get_match_data(dev);
	s->clk = devm_clk_get(dev, NULL);
	if (IS_ERR(s->clk))
		return dev_err_probe(dev, PTR_ERR(s->clk), "clock\n");
	s->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(s->reset))
		return dev_err_probe(dev, PTR_ERR(s->reset), "reset\n");
	for (; s->num_supplies < MAX_SUPPLIES && s->info->supplies[s->num_supplies]; s->num_supplies++)
		s->supplies[s->num_supplies].supply = s->info->supplies[s->num_supplies];
	ret = devm_regulator_bulk_get(dev, s->num_supplies, s->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "supplies\n");
	ret = sensor_load(s);
	if (ret)
		return ret;

	v4l2_i2c_subdev_init(&s->sd, client, &sensor_ops);
	v4l2_i2c_subdev_set_name(&s->sd, client, s->info->name, NULL);
	s->sd.internal_ops = &sensor_internal_ops;
	s->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;

	ret = sensor_power_on(dev);
	if (ret)
		goto err_fw;
	ret = sensor_identify(s);
	if (ret)
		goto err_power;
	ret = sensor_init_ctrls(s);
	if (ret)
		goto err_power;
	s->sd.ctrl_handler = &s->ctrls;
	s->sd.state_lock = s->ctrls.lock;
	s->pad.flags = MEDIA_PAD_FL_SOURCE;
	ret = media_entity_pads_init(&s->sd.entity, 1, &s->pad);
	if (ret)
		goto err_ctrls;
	ret = v4l2_subdev_init_finalize(&s->sd);
	if (ret)
		goto err_entity;

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	ret = v4l2_async_register_subdev_sensor(&s->sd);
	if (ret)
		goto err_pm;
	pm_runtime_idle(dev);
	return 0;

err_pm:
	pm_runtime_dont_use_autosuspend(dev);
	pm_runtime_disable(dev);
	pm_runtime_set_suspended(dev);
	v4l2_subdev_cleanup(&s->sd);
err_entity:
	media_entity_cleanup(&s->sd.entity);
err_ctrls:
	v4l2_ctrl_handler_free(&s->ctrls);
err_power:
	sensor_power_off(dev);
err_fw:
	release_firmware(s->fw);
	return ret;
}

static void sensor_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct pd2502_sensor *s = to_sensor(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(&s->ctrls);
	pm_runtime_dont_use_autosuspend(&client->dev);
	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		sensor_power_off(&client->dev);
	pm_runtime_set_suspended(&client->dev);
	release_firmware(s->fw);
}

static DEFINE_RUNTIME_DEV_PM_OPS(sensor_pm_ops, sensor_power_off, sensor_power_on, NULL);

static const struct pd2502_sensor_info s5khp9_info = {
	.name = "s5khp9", .firmware = "pd2502/s5khp9.cam", .ids = { 0x1b73, 0x1b7b },
	.supplies = { "vddd", "vdda", "vddl", "vddio" }, .flip = 2,
};

static const struct pd2502_sensor_info imx09a_info = {
	.name = "imx09a", .firmware = "pd2502/imx09a.cam", .ids = { 0xa24a, 0xa24a },
	.supplies = { "link", "vdda", "vdda1", "vdda2", "vddl", "vddd", "vddio" }, .flip = 3,
};

static const struct of_device_id sensor_of_match[] = {
	{ .compatible = "samsung,s5khp9", .data = &s5khp9_info },
	{ .compatible = "sony,imx09a", .data = &imx09a_info },
	{ }
};
MODULE_DEVICE_TABLE(of, sensor_of_match);

static struct i2c_driver sensor_driver = {
	.driver = {
		.name = "pd2502-camera-sensor",
		.of_match_table = sensor_of_match,
		.pm = pm_ptr(&sensor_pm_ops),
	},
	.probe = sensor_probe,
	.remove = sensor_remove,
};
module_i2c_driver(sensor_driver);

MODULE_DESCRIPTION("S5KHP9 and IMX09A camera sensor driver");
MODULE_LICENSE("GPL");
