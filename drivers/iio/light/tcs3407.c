// SPDX-License-Identifier: GPL-2.0
/*
 * AMS TCS3407 Color / Ambient Light Sensor driver (Set B: revision 07)
 *
 * Written for Linux 6.18 IIO APIs using register definitions from
 * Samsung Exynos7870 3.18.140 kernel (drivers/sensors/tcs3407.c).
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm.h>

#define TCS3407_REG_ENABLE		0x80
#define TCS3407_REG_ATIME		0x81
#define TCS3407_REG_REVID		0x91
#define TCS3407_REG_ID			0x92
#define TCS3407_REG_STATUS		0x93
#define TCS3407_REG_ADATA0L		0x95

#define TCS3407_ENABLE_PON		BIT(0)
#define TCS3407_ENABLE_AEN		BIT(1)
#define TCS3407_DEVICE_ID		0x18

struct tcs3407_data {
	struct i2c_client *client;
	struct mutex lock;
};

#define TCS3407_COLOR_CHAN(_color, _reg) {			\
	.type = IIO_INTENSITY,					\
	.modified = 1,						\
	.channel2 = IIO_MOD_LIGHT_##_color,			\
	.address = _reg,					\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),		\
}

static const struct iio_chan_spec tcs3407_channels[] = {
	TCS3407_COLOR_CHAN(CLEAR, TCS3407_REG_ADATA0L),
	TCS3407_COLOR_CHAN(RED,   TCS3407_REG_ADATA0L + 2),
	TCS3407_COLOR_CHAN(GREEN, TCS3407_REG_ADATA0L + 4),
	TCS3407_COLOR_CHAN(BLUE,  TCS3407_REG_ADATA0L + 6),
};

static int tcs3407_read_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int *val, int *val2, long mask)
{
	struct tcs3407_data *data = iio_priv(indio_dev);
	int ret;

	if (mask != IIO_CHAN_INFO_RAW)
		return -EINVAL;

	mutex_lock(&data->lock);
	ret = i2c_smbus_read_word_data(data->client, chan->address);
	mutex_unlock(&data->lock);
	if (ret < 0)
		return ret;

	*val = ret;
	return IIO_VAL_INT;
}

static const struct iio_info tcs3407_info = {
	.read_raw = tcs3407_read_raw,
};

static int tcs3407_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct iio_dev *indio_dev;
	struct tcs3407_data *data;
	int ret, id;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_WORD_DATA))
		return -ENODEV;

	id = i2c_smbus_read_byte_data(client, TCS3407_REG_ID);
	if (id < 0)
		return dev_err_probe(dev, id, "failed to read chip ID\n");

	if (id != TCS3407_DEVICE_ID)
		dev_warn(dev, "unexpected TCS3407 ID: 0x%02x\n", id);

	indio_dev = devm_iio_device_alloc(dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	data = iio_priv(indio_dev);
	data->client = client;
	mutex_init(&data->lock);
	i2c_set_clientdata(client, indio_dev);

	indio_dev->info = &tcs3407_info;
	indio_dev->name = "tcs3407";
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = tcs3407_channels;
	indio_dev->num_channels = ARRAY_SIZE(tcs3407_channels);

	/* 50 ms integration time, as configured by the Samsung 3.18 driver:
	 * ATIME = 50000us / 2816us-per-step = 17.
	 */
	ret = i2c_smbus_write_byte_data(client, TCS3407_REG_ATIME, 17);
	if (ret < 0)
		return ret;

	ret = i2c_smbus_write_byte_data(client, TCS3407_REG_ENABLE,
					TCS3407_ENABLE_PON | TCS3407_ENABLE_AEN);
	if (ret < 0)
		return ret;

	return devm_iio_device_register(dev, indio_dev);
}

static void tcs3407_remove(struct i2c_client *client)
{
	i2c_smbus_write_byte_data(client, TCS3407_REG_ENABLE, 0x00);
}

static int tcs3407_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	return i2c_smbus_write_byte_data(client, TCS3407_REG_ENABLE, 0x00);
}

static int tcs3407_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	return i2c_smbus_write_byte_data(client, TCS3407_REG_ENABLE,
					 TCS3407_ENABLE_PON | TCS3407_ENABLE_AEN);
}

static DEFINE_SIMPLE_DEV_PM_OPS(tcs3407_pm_ops, tcs3407_suspend, tcs3407_resume);

static const struct i2c_device_id tcs3407_id[] = {
	{ "tcs3407", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tcs3407_id);

static const struct of_device_id tcs3407_of_match[] = {
	{ .compatible = "ams,tcs3407" },
	{ .compatible = "tcs3407-i2c" },
	{ }
};
MODULE_DEVICE_TABLE(of, tcs3407_of_match);

static struct i2c_driver tcs3407_driver = {
	.driver = {
		.name = "tcs3407",
		.of_match_table = tcs3407_of_match,
		.pm = pm_sleep_ptr(&tcs3407_pm_ops),
	},
	.probe = tcs3407_probe,
	.remove = tcs3407_remove,
	.id_table = tcs3407_id,
};
module_i2c_driver(tcs3407_driver);

MODULE_DESCRIPTION("AMS TCS3407 Color Light Sensor Driver");
MODULE_LICENSE("GPL");
