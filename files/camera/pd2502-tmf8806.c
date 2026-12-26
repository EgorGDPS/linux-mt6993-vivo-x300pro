// SPDX-License-Identifier: GPL-2.0-only
/*
 * ams-OSRAM TMF8806 laser distance sensor
 *
 * Written from the public application note AN001069. The sensor runs the
 * measurement program in its ROM, so no firmware is needed. It has power for
 * as long as somebody keeps reading.
 */
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>

#define TMF_APPID		0x00
#define TMF_APP0		0xc0
#define TMF_REQUEST		0x02
#define TMF_CONFIG		0x06
#define TMF_STATUS		0x1d	/* status, contents, tid, number, info, distance (2) */
#define TMF_RESULT		0x55
#define TMF_ENABLE		0xe0
#define TMF_READY		0x41
#define TMF_INT_STATUS		0xe1
#define TMF_ID			0xe3
#define TMF_CHIP_ID		0x09

#define TMF_MIN_RELIABILITY	4
#define TMF_OFF_DELAY_MS	2000

struct tmf8806 {
	struct i2c_client *client;
	struct regulator *vdd;
	struct mutex lock;	/* one reader at a time */
	bool fresh;		/* no result since power came on */
	int distance;		/* in mm, or an error */
};

/* 900000 pulses every 33 ms, without factory calibration, and go */
static const u8 tmf_start[] = { 0x00, 0x00, 0x10, 0x02, 0x00, 0x00, 0x06, 0x21, 0x84, 0x03, 0x02 };

static int tmf_wait(struct i2c_client *client, u8 reg, u8 value)
{
	int ret, val;

	ret = read_poll_timeout(i2c_smbus_read_byte_data, val, val == value, 1000, 50000,
				false, client, reg);
	return ret && val < 0 ? val : ret;
}

static int tmf_resume(struct device *dev)
{
	struct tmf8806 *tmf = iio_priv(dev_get_drvdata(dev));
	struct i2c_client *client = tmf->client;
	int ret;

	ret = regulator_enable(tmf->vdd);
	if (ret)
		return ret;
	usleep_range(3000, 3500);

	ret = i2c_smbus_write_byte_data(client, TMF_ENABLE, 1);
	if (!ret)
		ret = tmf_wait(client, TMF_ENABLE, TMF_READY);
	if (!ret)
		ret = i2c_smbus_write_byte_data(client, TMF_REQUEST, TMF_APP0);
	if (!ret)
		ret = tmf_wait(client, TMF_APPID, TMF_APP0);
	if (!ret)
		ret = i2c_smbus_write_byte_data(client, TMF_INT_STATUS, 1);
	if (!ret)
		ret = i2c_smbus_write_i2c_block_data(client, TMF_CONFIG,
						     sizeof(tmf_start), tmf_start);
	if (ret)
		regulator_disable(tmf->vdd);
	tmf->fresh = true;
	return ret;
}

static int tmf_suspend(struct device *dev)
{
	struct tmf8806 *tmf = iio_priv(dev_get_drvdata(dev));

	return regulator_disable(tmf->vdd);
}

static int tmf_update(struct tmf8806 *tmf)
{
	struct i2c_client *client = tmf->client;
	u8 res[7];
	int ret;

	if (tmf->fresh) {
		ret = read_poll_timeout(i2c_smbus_read_byte_data, ret, ret, 4000, 150000,
					false, client, TMF_INT_STATUS) ?: ret;
	} else {
		ret = i2c_smbus_read_byte_data(client, TMF_INT_STATUS);
	}
	if (ret < 0)
		return ret;
	if (!(ret & 1))
		return 0;	/* the last one is still the newest */

	ret = i2c_smbus_write_byte_data(client, TMF_INT_STATUS, 1);
	if (ret)
		return ret;
	ret = i2c_smbus_read_i2c_block_data(client, TMF_STATUS, sizeof(res), res);
	if (ret != sizeof(res))
		return ret < 0 ? ret : -EIO;
	if (res[1] != TMF_RESULT)
		return 0;

	tmf->fresh = false;
	if ((res[4] & 0x3f) >= TMF_MIN_RELIABILITY)
		tmf->distance = res[5] | res[6] << 8;
	else
		tmf->distance = -ENODATA;	/* nothing in reach */
	return 0;
}

static int tmf_read_raw(struct iio_dev *indio_dev, struct iio_chan_spec const *chan,
			int *val, int *val2, long mask)
{
	struct tmf8806 *tmf = iio_priv(indio_dev);
	struct device *dev = &tmf->client->dev;
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_SCALE:
		*val = 0;
		*val2 = 1000;	/* mm */
		return IIO_VAL_INT_PLUS_MICRO;
	case IIO_CHAN_INFO_RAW:
		ret = pm_runtime_resume_and_get(dev);
		if (ret)
			return ret;
		mutex_lock(&tmf->lock);
		ret = tmf_update(tmf);
		if (!ret)
			ret = tmf->fresh ? -ENODATA : tmf->distance;
		mutex_unlock(&tmf->lock);
		pm_runtime_mark_last_busy(dev);
		pm_runtime_put_autosuspend(dev);
		if (ret < 0)
			return ret;
		*val = ret;
		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static const struct iio_info tmf_info = {
	.read_raw = tmf_read_raw,
};

static const struct iio_chan_spec tmf_channels[] = { {
	.type = IIO_DISTANCE,
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_SCALE),
} };

static int tmf_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct iio_dev *indio_dev;
	struct tmf8806 *tmf;
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*tmf));
	if (!indio_dev)
		return -ENOMEM;
	tmf = iio_priv(indio_dev);
	tmf->client = client;
	i2c_set_clientdata(client, indio_dev);
	ret = devm_mutex_init(dev, &tmf->lock);
	if (ret)
		return ret;

	tmf->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(tmf->vdd))
		return dev_err_probe(dev, PTR_ERR(tmf->vdd), "no supply\n");

	ret = regulator_enable(tmf->vdd);
	if (ret)
		return ret;
	usleep_range(3000, 3500);
	ret = i2c_smbus_read_byte_data(client, TMF_ID);
	regulator_disable(tmf->vdd);
	if (ret < 0)
		return dev_err_probe(dev, ret, "sensor does not answer\n");
	if ((ret & 0x3f) != TMF_CHIP_ID)
		return dev_err_probe(dev, -ENODEV, "unexpected chip %02x\n", ret);

	indio_dev->name = "tmf8806";
	indio_dev->info = &tmf_info;
	indio_dev->channels = tmf_channels;
	indio_dev->num_channels = ARRAY_SIZE(tmf_channels);
	indio_dev->modes = INDIO_DIRECT_MODE;

	pm_runtime_set_autosuspend_delay(dev, TMF_OFF_DELAY_MS);
	pm_runtime_use_autosuspend(dev);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	return devm_iio_device_register(dev, indio_dev);
}

static DEFINE_RUNTIME_DEV_PM_OPS(tmf_pm_ops, tmf_suspend, tmf_resume, NULL);

static const struct of_device_id tmf_of_match[] = {
	{ .compatible = "ams,tmf8806" },
	{ }
};
MODULE_DEVICE_TABLE(of, tmf_of_match);

static struct i2c_driver tmf_driver = {
	.driver = {
		.name = "pd2502-tmf8806",
		.of_match_table = tmf_of_match,
		.pm = pm_ptr(&tmf_pm_ops),
	},
	.probe = tmf_probe,
};
module_i2c_driver(tmf_driver);

MODULE_DESCRIPTION("ams-OSRAM TMF8806 laser distance sensor");
MODULE_LICENSE("GPL");
