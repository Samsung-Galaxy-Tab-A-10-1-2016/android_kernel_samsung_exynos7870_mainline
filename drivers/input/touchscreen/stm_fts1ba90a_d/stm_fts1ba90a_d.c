// SPDX-License-Identifier: GPL-2.0
/*
 * STMicroelectronics FingerTipS FTS1BA90A Dualization touchscreen driver
 * (Set B: revision 07 only)
 *
 * Written for Linux 6.18 APIs using register/probe definitions from the
 * Samsung Exynos7870 3.18.140 kernel (stm_fts1ba90a_d).
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/regulator/consumer.h>

#include "stm_fts1ba90a_d.h"

struct d_fts_data {
	struct i2c_client *client;
	struct input_dev *input;
	struct touchscreen_properties prop;
	struct regulator *vdd;
	struct regulator *avdd;
	struct mutex lock;
	u16 max_x;
	u16 max_y;
	bool suspended;
};

static int d_fts_write_reg(struct i2c_client *client, u8 *reg, int len)
{
	struct i2c_msg msg = {
		.addr = client->addr,
		.flags = 0,
		.len = len,
		.buf = reg,
	};
	int ret;

	ret = i2c_transfer(client->adapter, &msg, 1);
	return ret == 1 ? 0 : (ret < 0 ? ret : -EIO);
}

static int d_fts_read_reg(struct i2c_client *client, u8 *cmd, int cmd_len,
			  u8 *buf, int buf_len)
{
	struct i2c_msg msgs[2] = {
		{
			.addr = client->addr,
			.flags = 0,
			.len = cmd_len,
			.buf = cmd,
		},
		{
			.addr = client->addr,
			.flags = I2C_M_RD,
			.len = buf_len,
			.buf = buf,
		},
	};
	int ret;

	ret = i2c_transfer(client->adapter, msgs, 2);
	return ret == 2 ? 0 : (ret < 0 ? ret : -EIO);
}

static int d_fts_write_cmd(struct i2c_client *client, u8 cmd)
{
	return d_fts_write_reg(client, &cmd, 1);
}

/*
 * The FTS1BA90A boots into a loader state after power-up. Like the stock
 * driver (fts_systemreset + fts_wait_for_ready) issue the I2C system reset
 * and wait for the "controller ready" status event before talking to it;
 * until then every register read returns zeros.
 */
static int d_fts_system_reset(struct i2c_client *client)
{
	u8 rst[6] = { 0xFA, 0x20, 0x00, 0x00, 0x24, 0x81 };
	u8 reg = D_FTS_READ_ONE_EVENT;
	u8 ev[8];
	int i, ret;

	ret = d_fts_write_reg(client, rst, sizeof(rst));
	if (ret)
		return ret;
	msleep(10);

	for (i = 0; i < 50; i++) {
		ret = d_fts_read_reg(client, &reg, 1, ev, sizeof(ev));
		/* eid=1 status event, stype=2 information, id 0 = ready */
		if (i < 3 || i == 49)
			dev_info(&client->dev, "ready poll %d: ret %d ev %8ph\n",
				 i, ret, ev);
		if (!ret && ((ev[0] >> 2) & 0xf) == 2 && ev[1] == 0x00)
			return 0;
		msleep(20);
	}

	return -ETIMEDOUT;
}

static int d_fts_power_ctrl(struct d_fts_data *ts, bool on)
{
	int ret = 0;

	if (on) {
		/* stock fts_power_ctrl order: avdd, 1 ms, dvdd, settle */
		if (ts->avdd) {
			ret = regulator_enable(ts->avdd);
			if (ret)
				return ret;
		}
		usleep_range(1000, 2000);
		if (ts->vdd) {
			ret = regulator_enable(ts->vdd);
			if (ret) {
				if (ts->avdd)
					regulator_disable(ts->avdd);
				return ret;
			}
		}
		msleep(20);
	} else {
		if (ts->avdd)
			regulator_disable(ts->avdd);
		if (ts->vdd)
			regulator_disable(ts->vdd);
	}

	return 0;
}

static void d_fts_release_all_fingers(struct d_fts_data *ts)
{
	int i;

	for (i = 0; i < D_FTS_MAX_FINGERS; i++) {
		input_mt_slot(ts->input, i);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
	}
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static irqreturn_t d_fts_irq_thread(int irq, void *dev_id)
{
	struct d_fts_data *ts = dev_id;
	u8 reg = D_FTS_READ_ALL_EVENT;
	u8 data[D_FTS_FIFO_MAX * D_FTS_EVENT_SIZE];
	int i, ret;

	mutex_lock(&ts->lock);
	if (ts->suspended) {
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	ret = d_fts_read_reg(ts->client, &reg, 1, data, sizeof(data));
	if (ret) {
		dev_err_ratelimited(&ts->client->dev,
				    "failed to read events: %d\n", ret);
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	for (i = 0; i < D_FTS_FIFO_MAX; i++) {
		u8 *ev = &data[i * D_FTS_EVENT_SIZE];
		u8 event_id;

		if (ev[0] == 0x00 && ev[1] == 0x00)
			break;

		/* 0xF3 is an error report; its low two bits decode as 3,
		 * so it must be handled before the event-id dispatch.
		 */
		if (ev[0] == D_FTS_EVENT_ERROR_REPORT) {
			dev_warn(&ts->client->dev, "error event %8ph\n", ev);
			continue;
		}

		event_id = ev[0] & 0x03;

		if (event_id == D_FTS_COORDINATE_EVENT) {
			struct d_fts_event_coordinate *coord =
				(struct d_fts_event_coordinate *)ev;
			u8 tid = coord->tid;
			u16 x = (coord->x_11_4 << 4) | coord->x_3_0;
			u16 y = (coord->y_11_4 << 4) | coord->y_3_0;

			if (tid >= D_FTS_MAX_FINGERS)
				continue;

			input_mt_slot(ts->input, tid);

			switch (coord->tchsta) {
			case D_FTS_COORDINATE_ACTION_PRESS:
			case D_FTS_COORDINATE_ACTION_MOVE:
				input_mt_report_slot_state(ts->input,
							   MT_TOOL_FINGER, true);
				touchscreen_report_pos(ts->input, &ts->prop, x, y,
						       true);
				input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR,
						 coord->major);
				input_report_abs(ts->input, ABS_MT_TOUCH_MINOR,
						 coord->minor);
				break;
			case D_FTS_COORDINATE_ACTION_RELEASE:
				input_mt_report_slot_state(ts->input,
							   MT_TOOL_FINGER, false);
				break;
			default:
				break;
			}

			if (coord->left_event == 0)
				break;
		} else if (event_id == D_FTS_STATUS_EVENT) {
			dev_dbg(&ts->client->dev, "status event %8ph\n", ev);
		}
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
	mutex_unlock(&ts->lock);

	return IRQ_HANDLED;
}

static int d_fts_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct d_fts_data *ts;
	u8 cmd = D_FTS_READ_DEVICE_ID;
	u8 id[8] = { 0 };
	u32 coords[2] = { 1200, 1920 };
	int ret, i;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->client = client;
	mutex_init(&ts->lock);
	i2c_set_clientdata(client, ts);

	ts->vdd = devm_regulator_get_optional(dev, "vdd");
	if (IS_ERR(ts->vdd)) {
		if (PTR_ERR(ts->vdd) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		ts->vdd = NULL;
	}

	ts->avdd = devm_regulator_get_optional(dev, "avdd");
	if (IS_ERR(ts->avdd)) {
		if (PTR_ERR(ts->avdd) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		ts->avdd = NULL;
	}

	ret = d_fts_power_ctrl(ts, true);
	if (ret)
		return ret;

	for (i = 0; i < 3; i++) {
		ret = d_fts_system_reset(client);
		if (!ret)
			break;
		dev_warn(dev, "no controller ready event after reset (try %d): %d\n",
			 i, ret);
		/* stock fts_init(): power cycle the IC and try again */
		d_fts_power_ctrl(ts, false);
		msleep(20);
		ret = d_fts_power_ctrl(ts, true);
		if (ret)
			return ret;
	}

	/* ID bytes are at offsets 2 and 3 of the 5 byte answer (stock). */
	ret = d_fts_read_reg(client, &cmd, 1, id, 5);
	if (ret) {
		dev_err(dev, "failed to read device ID: %d\n", ret);
		goto err_power;
	}

	dev_info(dev, "chip ID: %02x %02x %02x %02x %02x\n",
		 id[0], id[1], id[2], id[3], id[4]);
	if (id[2] != D_FTS_ID0 || id[3] != D_FTS_ID1)
		dev_warn(dev, "unexpected chip ID\n");

	of_property_read_u32_array(dev->of_node, "stm,max_coords", coords, 2);
	ts->max_x = coords[0];
	ts->max_y = coords[1];

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input) {
		ret = -ENOMEM;
		goto err_power;
	}

	ts->input->name = "sec_touchscreen";
	ts->input->id.bustype = BUS_I2C;
	ts->input->dev.parent = dev;

	input_set_abs_params(ts->input, ABS_MT_POSITION_X, 0, ts->max_x, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y, 0, ts->max_y, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MINOR, 0, 255, 0, 0);
	touchscreen_parse_properties(ts->input, true, &ts->prop);

	ret = input_mt_init_slots(ts->input, D_FTS_MAX_FINGERS,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		goto err_power;

	ret = input_register_device(ts->input);
	if (ret)
		goto err_power;

	ret = d_fts_write_cmd(client, D_FTS_CMD_CLEAR_ALL_EVENT);
	if (ret)
		goto err_power;
	ret = d_fts_write_cmd(client, D_FTS_CMD_SENSE_ON);
	if (ret)
		goto err_power;

	ret = devm_request_threaded_irq(dev, client->irq, NULL,
					d_fts_irq_thread,
					IRQF_ONESHOT,
					D_FTS_TS_DRV_NAME, ts);
	if (ret) {
		dev_err(dev, "failed to request IRQ %d: %d\n", client->irq, ret);
		goto err_power;
	}

	return 0;

err_power:
	d_fts_power_ctrl(ts, false);
	return ret;
}

static void d_fts_remove(struct i2c_client *client)
{
	struct d_fts_data *ts = i2c_get_clientdata(client);

	d_fts_write_cmd(client, D_FTS_CMD_SENSE_OFF);
	d_fts_power_ctrl(ts, false);
}

static int d_fts_suspend(struct device *dev)
{
	struct d_fts_data *ts = dev_get_drvdata(dev);

	mutex_lock(&ts->lock);
	ts->suspended = true;
	mutex_unlock(&ts->lock);

	/* The threaded IRQ waits on ts->lock: never disable_irq() while
	 * holding it, otherwise suspend deadlocks against synchronize_irq().
	 */
	disable_irq(ts->client->irq);

	d_fts_write_cmd(ts->client, D_FTS_CMD_SENSE_OFF);
	d_fts_release_all_fingers(ts);
	d_fts_power_ctrl(ts, false);

	return 0;
}

static int d_fts_resume(struct device *dev)
{
	struct d_fts_data *ts = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&ts->lock);
	ret = d_fts_power_ctrl(ts, true);
	if (!ret) {
		d_fts_system_reset(ts->client);
		ret = d_fts_write_cmd(ts->client, D_FTS_CMD_CLEAR_ALL_EVENT);
		if (!ret)
			ret = d_fts_write_cmd(ts->client, D_FTS_CMD_SENSE_ON);
	}
	ts->suspended = false;
	enable_irq(ts->client->irq);
	mutex_unlock(&ts->lock);

	return ret;
}

static DEFINE_SIMPLE_DEV_PM_OPS(d_fts_pm_ops,
				d_fts_suspend, d_fts_resume);

static const struct i2c_device_id d_fts_id[] = {
	{ D_FTS_TS_DRV_NAME, 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, d_fts_id);

static const struct of_device_id d_fts_of_match[] = {
	{ .compatible = "stm,d_fts_touch" },
	{ }
};
MODULE_DEVICE_TABLE(of, d_fts_of_match);

static struct i2c_driver d_fts_driver = {
	.driver = {
		.name = D_FTS_TS_DRV_NAME,
		.of_match_table = d_fts_of_match,
		.pm = pm_sleep_ptr(&d_fts_pm_ops),
	},
	.probe = d_fts_probe,
	.remove = d_fts_remove,
	.id_table = d_fts_id,
};
module_i2c_driver(d_fts_driver);

MODULE_DESCRIPTION("STMicroelectronics FTS1BA90A Dualization Touchscreen Driver");
MODULE_LICENSE("GPL");
