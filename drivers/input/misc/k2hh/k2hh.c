// SPDX-License-Identifier: GPL-2.0-only
/*
 * STMicroelectronics K2HH 3-axis accelerometer.
 *
 * Lightweight port of the Samsung 3.18 drivers/sensors/k2hh.c interface
 * to mainline 6.18: I2C probe, axis mapping/negation from device tree and
 * polled input reports (the vendor driver used a private sensor hub
 * interface which no longer exists in mainline).
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define K2HH_REG_WHOAMI		0x0f
#define K2HH_REG_CTRL1		0x20
#define K2HH_REG_AXISDATA	0x28
#define K2HH_CHIP_ID		0x41
#define K2HH_DEFAULT_POLL_MS	100
#define K2HH_1G			8192

struct k2hh_data {
	struct i2c_client *client;
	struct input_dev *input;
	struct delayed_work work;
	u8 axis_map[3];
	u8 negate[3];
	unsigned int poll_ms;
};

static int k2hh_read_xyz(struct k2hh_data *k, int v[3])
{
	u8 buf[6];
	int ret, i, raw[3];

	ret = i2c_smbus_read_i2c_block_data(k->client, K2HH_REG_AXISDATA,
					    sizeof(buf), buf);
	if (ret != sizeof(buf))
		return ret < 0 ? ret : -EIO;

	raw[0] = (s16)((buf[1] << 8) | buf[0]);
	raw[1] = (s16)((buf[3] << 8) | buf[2]);
	raw[2] = (s16)((buf[5] << 8) | buf[4]);

	for (i = 0; i < 3; i++) {
		if (k->axis_map[i] > 2)
			return -EINVAL;
		v[i] = k->negate[i] ? -raw[k->axis_map[i]] : raw[k->axis_map[i]];
	}

	return 0;
}

static void k2hh_poll(struct work_struct *work)
{
	struct k2hh_data *k = container_of(work, struct k2hh_data, work.work);
	int v[3];

	if (!k2hh_read_xyz(k, v)) {
		input_report_abs(k->input, ABS_X, v[0]);
		input_report_abs(k->input, ABS_Y, v[1]);
		input_report_abs(k->input, ABS_Z, v[2]);
		input_sync(k->input);
	}

	schedule_delayed_work(&k->work, msecs_to_jiffies(k->poll_ms));
}

static int k2hh_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct k2hh_data *k;
	int ret, id;
	u32 tmp;

	if (!i2c_check_functionality(client->adapter,
				     I2C_FUNC_SMBUS_BYTE_DATA |
				     I2C_FUNC_SMBUS_READ_I2C_BLOCK))
		return -ENODEV;

	id = i2c_smbus_read_byte_data(client, K2HH_REG_WHOAMI);
	if (id < 0)
		return dev_err_probe(dev, id, "failed to read chip ID\n");
	if (id != K2HH_CHIP_ID)
		return dev_err_probe(dev, -ENODEV, "unexpected chip ID 0x%02x\n",
				     id);

	k = devm_kzalloc(dev, sizeof(*k), GFP_KERNEL);
	if (!k)
		return -ENOMEM;
	k->client = client;
	i2c_set_clientdata(client, k);

	k->axis_map[0] = 0;
	k->axis_map[1] = 1;
	k->axis_map[2] = 2;
	k->negate[2] = 1;
	k->poll_ms = K2HH_DEFAULT_POLL_MS;

	if (!of_property_read_u32(dev->of_node, "k2hh,axis_map_x", &tmp) &&
	    tmp < 3)
		k->axis_map[0] = tmp;
	if (!of_property_read_u32(dev->of_node, "k2hh,axis_map_y", &tmp) &&
	    tmp < 3)
		k->axis_map[1] = tmp;
	if (!of_property_read_u32(dev->of_node, "k2hh,axis_map_z", &tmp) &&
	    tmp < 3)
		k->axis_map[2] = tmp;
	if (!of_property_read_u32(dev->of_node, "k2hh,negate_x", &tmp))
		k->negate[0] = !!tmp;
	if (!of_property_read_u32(dev->of_node, "k2hh,negate_y", &tmp))
		k->negate[1] = !!tmp;
	if (!of_property_read_u32(dev->of_node, "k2hh,negate_z", &tmp))
		k->negate[2] = !!tmp;
	if (!of_property_read_u32(dev->of_node, "k2hh,poll_interval", &tmp) &&
	    tmp >= 5 && tmp <= 1000)
		k->poll_ms = tmp;

	/* Enable all three axes in normal mode. */
	ret = i2c_smbus_write_byte_data(client, K2HH_REG_CTRL1,
					GENMASK(2, 0));
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable sensor\n");

	k->input = devm_input_allocate_device(dev);
	if (!k->input)
		return -ENOMEM;
	k->input->name = "k2hh accelerometer";
	k->input->phys = "k2hh/i2c";
	k->input->id.bustype = BUS_I2C;
	k->input->dev.parent = dev;

	input_set_abs_params(k->input, ABS_X, -K2HH_1G, K2HH_1G, 0, 0);
	input_set_abs_params(k->input, ABS_Y, -K2HH_1G, K2HH_1G, 0, 0);
	input_set_abs_params(k->input, ABS_Z, -K2HH_1G, K2HH_1G, 0, 0);

	ret = input_register_device(k->input);
	if (ret)
		return ret;

	INIT_DELAYED_WORK(&k->work, k2hh_poll);
	schedule_delayed_work(&k->work, 0);

	return 0;
}

static void k2hh_remove(struct i2c_client *client)
{
	struct k2hh_data *k = i2c_get_clientdata(client);

	cancel_delayed_work_sync(&k->work);
}

static int k2hh_suspend(struct device *dev)
{
	struct k2hh_data *k = i2c_get_clientdata(to_i2c_client(dev));

	cancel_delayed_work_sync(&k->work);
	return 0;
}

static int k2hh_resume(struct device *dev)
{
	struct k2hh_data *k = i2c_get_clientdata(to_i2c_client(dev));

	schedule_delayed_work(&k->work, 0);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(k2hh_pm_ops, k2hh_suspend, k2hh_resume);

static const struct i2c_device_id k2hh_id[] = {
	{ "k2hh", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, k2hh_id);

static const struct of_device_id k2hh_of_match[] = {
	{ .compatible = "k2hh-i2c" },
	{ }
};
MODULE_DEVICE_TABLE(of, k2hh_of_match);

static struct i2c_driver k2hh_driver = {
	.driver = {
		.name = "k2hh",
		.of_match_table = k2hh_of_match,
		.pm = &k2hh_pm_ops,
	},
	.probe = k2hh_probe,
	.remove = k2hh_remove,
	.id_table = k2hh_id,
};
module_i2c_driver(k2hh_driver);

MODULE_DESCRIPTION("STMicroelectronics K2HH accelerometer");
MODULE_LICENSE("GPL");
