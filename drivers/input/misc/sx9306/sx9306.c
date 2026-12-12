// SPDX-License-Identifier: GPL-2.0-only
/*
 * Semtech SX9306 capacitive grip sensor driver.
 *
 * Ported from the Samsung exynos7870 3.18 vendor driver
 * (drivers/sensors/sx9306.c).  Firmware update, sysfs and Samsung-specific
 * notifier/wakelock code are intentionally left out: this driver only
 * handles chip setup and grip-state reporting.
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/string.h>

#include "sx9306.h"

static const struct sx9306_reg_data sx9306_default_regs[SX9306_NUM_REGS] = {
	[SX9306_REG_IRQ_ENABLE]	= { SX9306_IRQ_ENABLE_REG, 0x60 },
	[SX9306_REG_CTRL0]	= { SX9306_CPS_CTRL0_REG,  0x04 },
	[SX9306_REG_CTRL1]	= { SX9306_CPS_CTRL1_REG,  0x43 },
	[SX9306_REG_CTRL2]	= { SX9306_CPS_CTRL2_REG,  0x5f },
	[SX9306_REG_CTRL3]	= { SX9306_CPS_CTRL3_REG,  0x01 },
	[SX9306_REG_CTRL4]	= { SX9306_CPS_CTRL4_REG,  0x80 },
	[SX9306_REG_CTRL5]	= { SX9306_CPS_CTRL5_REG,  0x0E },
	[SX9306_REG_CTRL6]	= { SX9306_CPS_CTRL6_REG,  0x0A },
	[SX9306_REG_CTRL7]	= { SX9306_CPS_CTRL7_REG,  0x00 },
	[SX9306_REG_CTRL8]	= { SX9306_CPS_CTRL8_REG,  0x00 },
	[SX9306_REG_SAR_CTRL0]	= { SX9306_SAR_CTRL0_REG,  0xC0 },
	[SX9306_REG_SAR_CTRL1]	= { SX9306_SAR_CTRL1_REG,  0xAA },
};

/* DT overrides for the CTRL0..CTRL10 properties used by the vendor driver */
static const char * const sx9306_ctrl_names[SX9306_NUM_REGS] = {
	[SX9306_REG_CTRL0]	= "sx9306-i2c,ctrl0",
	[SX9306_REG_CTRL1]	= "sx9306-i2c,ctrl1",
	[SX9306_REG_CTRL2]	= "sx9306-i2c,ctrl2",
	[SX9306_REG_CTRL3]	= "sx9306-i2c,ctrl3",
	[SX9306_REG_CTRL4]	= "sx9306-i2c,ctrl4",
	[SX9306_REG_CTRL5]	= "sx9306-i2c,ctrl5",
	[SX9306_REG_CTRL6]	= "sx9306-i2c,ctrl6",
	[SX9306_REG_CTRL7]	= "sx9306-i2c,ctrl7",
	[SX9306_REG_CTRL8]	= "sx9306-i2c,ctrl8",
	[SX9306_REG_SAR_CTRL0]	= "sx9306-i2c,ctrl9",
	[SX9306_REG_SAR_CTRL1]	= "sx9306-i2c,ctrl10",
};

static int sx9306_read_reg(struct sx9306_data *data, u8 reg)
{
	int ret = i2c_smbus_read_byte_data(data->client, reg);

	if (ret < 0)
		dev_err(&data->client->dev, "failed to read 0x%02x: %d\n", reg, ret);

	return ret;
}

static int sx9306_write_reg(struct sx9306_data *data, u8 reg, u8 val)
{
	int ret = i2c_smbus_write_byte_data(data->client, reg, val);

	if (ret)
		dev_err(&data->client->dev,
			"failed to write 0x%02x = 0x%02x: %d\n", reg, val, ret);

	return ret;
}

/* IRQSTAT is read-to-clear; a failed read is treated as "no flags". */
static u8 sx9306_get_irqstatus(struct sx9306_data *data)
{
	int status = sx9306_read_reg(data, SX9306_IRQSTAT_REG);

	return status < 0 ? 0 : (u8)status;
}

static int sx9306_parse_dt(struct sx9306_data *data)
{
	struct i2c_client *client = data->client;
	struct device_node *np = client->dev.of_node;
	u32 val;
	int i;

	if (!np)
		return dev_err_probe(&client->dev, -ENODEV, "missing DT node\n");

	/*
	 * The interrupt is described in DT (including its active-low level),
	 * so use client->irq instead of the legacy nirq-gpio property.
	 */
	if (client->irq <= 0)
		return dev_err_probe(&client->dev, -EINVAL,
				     "no interrupt specified\n");

	for (i = SX9306_REG_CTRL0; i <= SX9306_REG_SAR_CTRL1; i++) {
		if (!of_property_read_u32(np, sx9306_ctrl_names[i], &val)) {
			data->regs[i].val = (u8)val;
			dev_dbg(&client->dev, "%s = 0x%02x\n",
				sx9306_ctrl_names[i], val);
		}
	}

	if (!of_property_read_u32(np, "sx9306-i2c,normal-thd", &val))
		data->normal_th = (u8)val;
	else
		data->normal_th = SX9306_DEFAULT_NORMAL_TH;

	if (!of_property_read_u32(np, "sx9306-i2c,ta-thd", &val))
		data->ta_th = (u8)val;
	else
		data->ta_th = data->normal_th;

	if (!of_property_read_u32(np, "sx9306-i2c,ch-main", &val) && val < 4)
		data->channel_main = (u8)val;
	else
		data->channel_main = 0;

	if (!of_property_read_u32(np, "sx9306-i2c,ch-sub1", &val))
		data->channel_sub1 = (u8)val;
	else
		data->channel_sub1 = 0xff;

	data->enable_csx = BIT(data->channel_main);

	dev_dbg(&client->dev,
		"normal-thd %u, ta-thd %u, ch-main %u, ch-sub1 %u\n",
		data->normal_th, data->ta_th, data->channel_main,
		data->channel_sub1);

	return 0;
}

static int sx9306_init_chip(struct sx9306_data *data)
{
	struct i2c_client *client = data->client;
	int ret;
	int i;

	ret = sx9306_write_reg(data, SX9306_SOFTRESET_REG, SX9306_SOFTRESET);
	if (ret)
		return ret;
	msleep(20);

	for (i = 0; i < SX9306_NUM_REGS; i++) {
		ret = sx9306_write_reg(data, data->regs[i].reg, data->regs[i].val);
		if (ret)
			return ret;
	}

	/* Threshold from DT overrides the default CTRL6 value. */
	ret = sx9306_write_reg(data, SX9306_CPS_CTRL6_REG, data->normal_th);
	if (ret)
		return ret;

	/* Normal mode: enable the configured sensor channel. */
	ret = sx9306_write_reg(data, SX9306_CPS_CTRL0_REG,
			       data->regs[SX9306_REG_CTRL0].val | data->enable_csx);
	if (ret)
		return ret;
	msleep(20);

	/* Offset calibration; allow the baseline to settle. */
	ret = sx9306_write_reg(data, SX9306_IRQSTAT_REG, 0xff);
	if (ret)
		return ret;
	msleep(400);

	/* Keep IRQs masked until the threaded handler has been installed. */
	return sx9306_write_reg(data, SX9306_IRQ_ENABLE_REG, 0);
}

static void sx9306_report_state(struct sx9306_data *data, bool touched)
{
	if (data->touched == touched)
		return;

	data->touched = touched;

	/* Keep the legacy "grip_sensor" ABI used by Samsung userland. */
	input_report_rel(data->input, REL_MISC, touched ? 1 : 2);
	/* Also expose a standard key for generic Android input handling. */
	input_report_key(data->input, BTN_TOUCH, touched);
	input_sync(data->input);
}

static void sx9306_process(struct sx9306_data *data)
{
	int status = sx9306_read_reg(data, SX9306_TCHCMPSTAT_REG);

	if (status < 0)
		return;

	sx9306_report_state(data,
			    status & (SX9306_TCHCMPSTAT_TCHSTAT0_FLAG <<
				      data->channel_main));
}

static irqreturn_t sx9306_irq_thread(int irq, void *dev_id)
{
	struct sx9306_data *data = dev_id;
	u8 irqstat = sx9306_get_irqstatus(data);

	if (irqstat & SX9306_IRQ_PROCESS_MASK)
		sx9306_process(data);

	return IRQ_HANDLED;
}

static int sx9306_probe(struct i2c_client *client)
{
	struct sx9306_data *data;
	struct input_dev *input;
	int status;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA))
		return dev_err_probe(&client->dev, -ENODEV,
				     "SMBus byte data not supported\n");

	data = devm_kzalloc(&client->dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->client = client;
	data->irq = client->irq;
	memcpy(data->regs, sx9306_default_regs, sizeof(data->regs));
	i2c_set_clientdata(client, data);

	ret = sx9306_parse_dt(data);
	if (ret)
		return ret;

	ret = sx9306_init_chip(data);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to initialize chip\n");

	input = devm_input_allocate_device(&client->dev);
	if (!input)
		return -ENOMEM;

	input->name = "grip_sensor";
	input->phys = dev_name(&client->dev);
	input->id.bustype = BUS_I2C;
	input->id.product = 0x9306;
	input_set_capability(input, EV_REL, REL_MISC);
	input_set_capability(input, EV_KEY, BTN_TOUCH);
	input_set_drvdata(input, data);

	ret = input_register_device(input);
	if (ret)
		return ret;
	data->input = input;

	/* Pick up the state we booted in, before the IRQ handler can run. */
	status = sx9306_read_reg(data, SX9306_TCHCMPSTAT_REG);
	if (status >= 0)
		sx9306_report_state(data,
				    status & (SX9306_TCHCMPSTAT_TCHSTAT0_FLAG <<
					      data->channel_main));
	sx9306_get_irqstatus(data); /* clear latched interrupts */

	ret = devm_request_threaded_irq(&client->dev, client->irq, NULL,
					sx9306_irq_thread, IRQF_ONESHOT,
					"sx9306", data);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to request IRQ %u\n", client->irq);

	return sx9306_write_reg(data, SX9306_IRQ_ENABLE_REG,
				data->regs[SX9306_REG_IRQ_ENABLE].val);
}

static void sx9306_set_sleep(struct sx9306_data *data)
{
	sx9306_write_reg(data, SX9306_IRQ_ENABLE_REG, 0);
	sx9306_write_reg(data, SX9306_CPS_CTRL0_REG,
			 data->regs[SX9306_REG_CTRL0].val);
}

static void sx9306_remove(struct i2c_client *client)
{
	struct sx9306_data *data = i2c_get_clientdata(client);

	/* Mask the IRQ before devm tears down the handler and input device. */
	sx9306_set_sleep(data);
}

static void sx9306_shutdown(struct i2c_client *client)
{
	struct sx9306_data *data = i2c_get_clientdata(client);

	sx9306_set_sleep(data);
}

static const struct of_device_id sx9306_of_match[] = {
	{ .compatible = "sx9306-i2c" },
	{ .compatible = "sx9306_wifi-i2c" },
	{ }
};
MODULE_DEVICE_TABLE(of, sx9306_of_match);

static const struct i2c_device_id sx9306_id[] = {
	{ "sx9306-i2c", 0 },
	{ "sx9306_wifi-i2c", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sx9306_id);

static int sx9306_suspend(struct device *dev)
{
	disable_irq(to_i2c_client(dev)->irq);
	return 0;
}

static int sx9306_resume(struct device *dev)
{
	enable_irq(to_i2c_client(dev)->irq);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(sx9306_pm_ops, sx9306_suspend, sx9306_resume);

static struct i2c_driver sx9306_driver = {
	.driver = {
		.name		= "sx9306",
		.of_match_table	= sx9306_of_match,
		.pm		= &sx9306_pm_ops,
	},
	.probe		= sx9306_probe,
	.remove		= sx9306_remove,
	.shutdown	= sx9306_shutdown,
	.id_table	= sx9306_id,
};
module_i2c_driver(sx9306_driver);

MODULE_DESCRIPTION("Semtech SX9306 capacitive grip sensor driver");
MODULE_AUTHOR("Samsung Electronics");
MODULE_LICENSE("GPL");
