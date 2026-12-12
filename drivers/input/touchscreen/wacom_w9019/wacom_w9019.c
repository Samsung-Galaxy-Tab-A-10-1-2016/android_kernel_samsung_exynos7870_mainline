// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Wacom W9010/W9019 EMR digitizer driver for Exynos7870 tablets.
 *
 * Protocol data and register definitions taken from the Samsung 3.18 kernel
 * driver drivers/input/wacom/w9019/. Rewritten for Linux 6.18 APIs.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/regulator/consumer.h>

#define WACOM_CMD_QUERY		0x2a
#define WACOM_QUERY_SIZE	14
#define WACOM_COORD_SIZE	12

#define WACOM_STATUS_RDY	BIT(7)
#define WACOM_STATUS_RUBBER	BIT(6)
#define WACOM_STATUS_STYLUS	BIT(5)
#define WACOM_STATUS_PROX	BIT(4)
#define WACOM_SOFTKEY		BIT(7)

struct wacom_w9019 {
	struct i2c_client *client;
	struct input_dev *input;
	u32 max_x;
	u32 max_y;
	u32 origin[2];
	u32 invert[3];
	u16 fw_version;
};

static int wacom_query(struct wacom_w9019 *wac)
{
	struct i2c_client *client = wac->client;
	u8 cmd = WACOM_CMD_QUERY;
	u8 buf[WACOM_QUERY_SIZE];
	int ret, i;

	for (i = 0; i < 3; i++) {
		ret = i2c_master_send(client, &cmd, 1);
		if (ret < 0) {
			msleep(50);
			continue;
		}

		msleep(50);
		ret = i2c_master_recv(client, buf, sizeof(buf));
		if (ret == sizeof(buf) && buf[0] == 0x0f) {
			wac->fw_version = ((u16)buf[7] << 8) | buf[8];
			dev_info(&client->dev, "W9019 firmware 0x%04x\n",
				 wac->fw_version);
			return 0;
		}
		msleep(50);
	}

	dev_warn(&client->dev, "query failed; continuing with DT limits\n");
	return 0;
}

static void wacom_report(struct wacom_w9019 *wac, const u8 *data)
{
	struct input_dev *input = wac->input;
	int x, y, pressure, prox, stylus, rubber;
	int tmp;
	u32 lim_x = wac->invert[2] ? wac->max_y : wac->max_x;
	u32 lim_y = wac->invert[2] ? wac->max_x : wac->max_y;

	/* Softkey report: ignore, handled by the tablet keys. */
	if (data[5] & WACOM_SOFTKEY)
		return;

	x = ((u16)data[1] << 8) | data[2];
	y = ((u16)data[3] << 8) | data[4];
	pressure = ((u16)data[5] << 8) | data[6];

	x -= wac->origin[0];
	y -= wac->origin[1];

	if (wac->invert[0])
		x = wac->max_x - x;
	if (wac->invert[1])
		y = wac->max_y - y;
	if (wac->invert[2]) {
		tmp = x;
		x = y;
		y = tmp;
	}

	if (x < 0 || y < 0 || x > (int)lim_x || y > (int)lim_y)
		return;

	prox = !!(data[0] & WACOM_STATUS_PROX);
	stylus = !!(data[0] & WACOM_STATUS_STYLUS);
	rubber = !!(data[0] & WACOM_STATUS_RUBBER);

	input_report_abs(input, ABS_X, x);
	input_report_abs(input, ABS_Y, y);
	input_report_abs(input, ABS_PRESSURE, pressure);
	input_report_abs(input, ABS_DISTANCE, data[7]);
	input_report_abs(input, ABS_TILT_X, (s8)data[9]);
	input_report_abs(input, ABS_TILT_Y, -(s8)data[8]);

	input_report_key(input, BTN_TOUCH, pressure > 0);
	input_report_key(input, BTN_STYLUS, stylus);
	input_report_key(input, BTN_TOOL_PEN, !rubber && (prox || pressure));
	input_report_key(input, BTN_TOOL_RUBBER, rubber && (prox || pressure));
	input_sync(input);
}

static irqreturn_t wacom_irq(int irq, void *dev_id)
{
	struct wacom_w9019 *wac = dev_id;
	u8 data[WACOM_COORD_SIZE];
	int ret;

	ret = i2c_master_recv(wac->client, data, sizeof(data));
	if (ret != sizeof(data))
		return IRQ_NONE;

	if (!(data[0] & WACOM_STATUS_RDY))
		return IRQ_NONE;

	wacom_report(wac, data);
	return IRQ_HANDLED;
}

static int wacom_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct wacom_w9019 *wac;
	u32 coords[2] = { 21658, 13536 };
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;

	wac = devm_kzalloc(dev, sizeof(*wac), GFP_KERNEL);
	if (!wac)
		return -ENOMEM;

	wac->client = client;
	i2c_set_clientdata(client, wac);

	of_property_read_u32_array(dev->of_node, "wacom,max_coords", coords, 2);
	of_property_read_u32_array(dev->of_node, "wacom,origin", wac->origin, 2);
	of_property_read_u32_array(dev->of_node, "wacom,invert", wac->invert, 3);
	wac->max_x = coords[0];
	wac->max_y = coords[1];

	ret = devm_regulator_get_enable_optional(dev, "vdd");
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable vdd\n");

	ret = devm_regulator_get_enable_optional(dev, "fwe");
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable fwe\n");

	wacom_query(wac);

	wac->input = devm_input_allocate_device(dev);
	if (!wac->input)
		return -ENOMEM;

	wac->input->name = "Wacom W9019 Digitizer";
	wac->input->phys = "wacom_w9019/i2c";
	wac->input->id.bustype = BUS_I2C;
	wac->input->dev.parent = dev;

	input_set_capability(wac->input, EV_KEY, BTN_TOUCH);
	input_set_capability(wac->input, EV_KEY, BTN_STYLUS);
	input_set_capability(wac->input, EV_KEY, BTN_TOOL_PEN);
	input_set_capability(wac->input, EV_KEY, BTN_TOOL_RUBBER);
	/* With wacom,invert[2] the axes are swapped, so the reported
	 * limits must be swapped as well (matches the 3.18 Samsung driver).
	 */
	input_set_abs_params(wac->input, ABS_X, 0,
			     wac->invert[2] ? wac->max_y : wac->max_x, 0, 0);
	input_set_abs_params(wac->input, ABS_Y, 0,
			     wac->invert[2] ? wac->max_x : wac->max_y, 0, 0);
	input_set_abs_params(wac->input, ABS_PRESSURE, 0, 2047, 0, 0);
	input_set_abs_params(wac->input, ABS_DISTANCE, 0, 255, 0, 0);
	input_set_abs_params(wac->input, ABS_TILT_X, -127, 127, 0, 0);
	input_set_abs_params(wac->input, ABS_TILT_Y, -127, 127, 0, 0);

	ret = input_register_device(wac->input);
	if (ret)
		return ret;

	if (client->irq > 0) {
		ret = devm_request_threaded_irq(dev, client->irq, NULL, wacom_irq,
						IRQF_ONESHOT, "wacom_w9019", wac);
		if (ret) {
			dev_err(dev, "failed to request IRQ %d: %d\n",
				client->irq, ret);
			return ret;
		}
	} else {
		dev_warn(dev, "no IRQ; digitizer will be polled only by userspace\n");
	}

	return 0;
}

static const struct i2c_device_id wacom_w9019_id[] = {
	{ "wacom_w9010", 0 },
	{ "wacom_w9019", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, wacom_w9019_id);

static const struct of_device_id wacom_w9019_of_match[] = {
	{ .compatible = "wacom,w9010" },
	{ .compatible = "wacom,w9019" },
	{ }
};
MODULE_DEVICE_TABLE(of, wacom_w9019_of_match);

static int wacom_suspend(struct device *dev)
{
	disable_irq(to_i2c_client(dev)->irq);
	return 0;
}

static int wacom_resume(struct device *dev)
{
	enable_irq(to_i2c_client(dev)->irq);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(wacom_pm_ops, wacom_suspend, wacom_resume);

static struct i2c_driver wacom_w9019_driver = {
	.driver = {
		.name = "wacom_w9019",
		.of_match_table = wacom_w9019_of_match,
		.pm = &wacom_pm_ops,
	},
	.probe = wacom_probe,
	.id_table = wacom_w9019_id,
};
module_i2c_driver(wacom_w9019_driver);

MODULE_DESCRIPTION("Wacom W9019 I2C EMR digitizer");
MODULE_LICENSE("GPL");
