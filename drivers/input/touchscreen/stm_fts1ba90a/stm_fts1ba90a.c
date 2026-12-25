// SPDX-License-Identifier: GPL-2.0
/*
 * STMicroelectronics FingerTipS FTS1BA90A touchscreen driver (Set A: base)
 *
 * Written for Linux 6.18 APIs using register/probe definitions from the
 * Samsung Exynos7870 3.18.140 kernel.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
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

#include "stm_fts1ba90a.h"

struct fts1ba90a_data {
	struct i2c_client *client;
	struct input_dev *input;
	struct touchscreen_properties prop;
	struct regulator *vdd;
	struct regulator *avdd;
	struct gpio_desc *irq_gpio;
	struct mutex lock;
	u16 max_x;
	u16 max_y;
	bool suspended;
	u8 keys;
};

static int fts1ba90a_write_reg(struct i2c_client *client, u8 *reg, int len)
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

static int fts1ba90a_read_reg(struct i2c_client *client, u8 *cmd, int cmd_len,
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

static int fts1ba90a_write_cmd(struct i2c_client *client, u8 cmd)
{
	return fts1ba90a_write_reg(client, &cmd, 1);
}

/*
 * The FTS1BA90A boots into a loader state after power-up. Like the stock
 * driver (fts_systemreset + fts_wait_for_ready) issue the I2C system reset
 * and wait for the "controller ready" status event before talking to it;
 * until then every register read returns zeros.
 */
static int fts1ba90a_system_reset(struct i2c_client *client)
{
	u8 rst[4] = { 0xB6, 0x00, 0x23, 0x01 };
	u8 reg = FTS_READ_ONE_EVENT;
	u8 ev[8];
	int i, ret;

	ret = fts1ba90a_write_reg(client, rst, sizeof(rst));
	if (ret)
		return ret;
	msleep(10);

	for (i = 0; i < 50; i++) {
		ret = fts1ba90a_read_reg(client, &reg, 1, ev, sizeof(ev));
		if (i < 3 || i == 49)
			dev_info(&client->dev, "ready poll %d: ret %d ev %8ph\n",
				 i, ret, ev);
		if (!ret && ev[0] == FTS_EVENTID_CONTROLLER_READY)
			return 0;
		if (!ret && ev[0] == FTS_EVENTID_ERROR &&
		    ev[1] == FTS_EVENTID_ERROR_FLASH_CORRUPTION)
			return -EIO;
		msleep(20);
	}

	return -ETIMEDOUT;
}

/* stock fts_get_version_info(): runs between the reset and the ID read */
static void fts1ba90a_read_release_info(struct i2c_client *client)
{
	u8 reg = FTS_READ_ONE_EVENT;
	u8 ev[8];
	int i;

	if (fts1ba90a_write_cmd(client, FTS_CMD_RELEASE_INFO))
		return;

	for (i = 0; i < 20; i++) {
		if (fts1ba90a_read_reg(client, &reg, 1, ev, sizeof(ev)))
			return;
		if (ev[0] == FTS_EVENTID_INTERNAL_RELEASE_INFO ||
		    ev[0] == FTS_EVENTID_EXTERNAL_RELEASE_INFO)
			dev_info(&client->dev, "release info %8ph\n", ev);
		if (ev[0] == FTS_EVENTID_EXTERNAL_RELEASE_INFO)
			return;
		msleep(10);
	}

	dev_warn(&client->dev, "no release info event\n");
}

/*
 * stock fts7 fts_interrupt_set(INT_ENABLE) for STM_VER5 (project "gtaxl"):
 * the controller's own interrupt output has to be switched on after each
 * system reset.
 */
static int fts1ba90a_interrupt_enable(struct i2c_client *client)
{
	u8 cmd[4] = { 0xB6, 0x00, 0x1C, 0x41 };

	return fts1ba90a_write_reg(client, cmd, sizeof(cmd));
}

static int fts1ba90a_power_ctrl(struct fts1ba90a_data *ts, bool on)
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

static void fts1ba90a_report_keys(struct fts1ba90a_data *ts, u8 keys)
{
	u8 changed = keys ^ ts->keys;

	if (changed & FTS_TOUCH_KEY_BACK)
		input_report_key(ts->input, KEY_BACK,
				 !!(keys & FTS_TOUCH_KEY_BACK));
	if (changed & FTS_TOUCH_KEY_RECENT)
		input_report_key(ts->input, FTS_KEYCODE_RECENT,
				 !!(keys & FTS_TOUCH_KEY_RECENT));
	ts->keys = keys;
}

static void fts1ba90a_release_all_fingers(struct fts1ba90a_data *ts)
{
	int i;

	for (i = 0; i < FTS_MAX_FINGERS; i++) {
		input_mt_slot(ts->input, i);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
	}
	input_mt_sync_frame(ts->input);
	fts1ba90a_report_keys(ts, 0);
	input_sync(ts->input);
}

static irqreturn_t fts1ba90a_irq_thread(int irq, void *dev_id)
{
	struct fts1ba90a_data *ts = dev_id;
	/* stock fts7 fts_interrupt_handler(), STM_VER5 */
	u8 count_cmd[3] = { 0xB6, 0x00, 0x45 };
	u8 reg = FTS_READ_ALL_EVENT;
	u8 data[FTS_FIFO_MAX * FTS_EVENT_SIZE];
	u8 val[2] = { 0 };
	int i, ret, count = 0;

	mutex_lock(&ts->lock);
	if (ts->suspended) {
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	ret = fts1ba90a_read_reg(ts->client, count_cmd, sizeof(count_cmd),
				 val, sizeof(val));
	if (!ret) {
		count = min((val[0] | (val[1] << 8)) >> 10, FTS_FIFO_MAX);
		if (count)
			ret = fts1ba90a_read_reg(ts->client, &reg, 1, data,
						 count * FTS_EVENT_SIZE);
	}
	if (ret) {
		dev_err_ratelimited(&ts->client->dev,
				    "failed to read events: %d\n", ret);
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	if (!count) {
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	for (i = 0; i < count; i++) {
		u8 *ev = &data[i * FTS_EVENT_SIZE];
		u8 event_id = ev[0] & 0x0F;
		u8 tid = (ev[0] >> 4) & 0x0F;

		if (ev[0] == FTS_EVENTID_NO_EVENT)
			continue;

		if (ev[0] == FTS_EVENTID_MSKEY) {
			fts1ba90a_report_keys(ts, ev[2]);
			continue;
		}

		if (ev[0] == FTS_EVENTID_ERROR) {
			dev_warn(&ts->client->dev, "error event %8ph\n", ev);
			continue;
		}

		if (event_id == FTS_EVENTID_ENTER_POINTER ||
		    event_id == FTS_EVENTID_MOTION_POINTER) {
			u16 x = ev[1] + ((ev[2] & 0x0f) << 8);
			u16 y = ((ev[2] & 0xf0) >> 4) + (ev[3] << 4);
			u8 bw = ev[4];
			u8 bh = ev[5];

			if (tid >= FTS_MAX_FINGERS)
				continue;

			input_mt_slot(ts->input, tid);
			input_mt_report_slot_state(ts->input,
						   MT_TOOL_FINGER, true);
			touchscreen_report_pos(ts->input, &ts->prop, x, y,
					       true);
			input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR,
					 max(bw, bh));
			input_report_abs(ts->input, ABS_MT_TOUCH_MINOR,
					 min(bw, bh));
		} else if (event_id == FTS_EVENTID_LEAVE_POINTER) {
			if (tid >= FTS_MAX_FINGERS)
				continue;
			input_mt_slot(ts->input, tid);
			input_mt_report_slot_state(ts->input,
						   MT_TOOL_FINGER, false);
		} else {
			dev_dbg(&ts->client->dev, "status event %8ph\n", ev);
		}
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
	mutex_unlock(&ts->lock);

	return IRQ_HANDLED;
}

static int fts1ba90a_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct fts1ba90a_data *ts;
	u8 id_cmd[3] = { 0xB6, 0x00, 0x07 };
	u8 id[8] = { 0 };
	u8 reg;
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

	ret = fts1ba90a_power_ctrl(ts, true);
	if (ret)
		return ret;

	for (i = 0; i < 3; i++) {
		ret = fts1ba90a_system_reset(client);
		if (!ret)
			break;
		dev_warn(dev, "no controller ready event after reset (try %d): %d\n",
			 i, ret);
		/* stock fts_init(): power cycle the IC and try again */
		fts1ba90a_power_ctrl(ts, false);
		msleep(20);
		ret = fts1ba90a_power_ctrl(ts, true);
		if (ret)
			return ret;
	}

	fts1ba90a_read_release_info(client);

	/* stock fts7 fts_read_chip_id(), STM_VER5: 7 bytes, ID at [1..2]. */
	ret = fts1ba90a_read_reg(client, id_cmd, sizeof(id_cmd), id, 7);
	if (ret) {
		dev_err(dev, "failed to read device ID: %d\n", ret);
		goto err_power;
	}

	dev_info(dev, "chip ID: %02x %02x %02x %02x %02x %02x\n",
		 id[1], id[2], id[3], id[4], id[5], id[6]);
	if (id[1] != FTS_ID0 ||
	    (id[2] != FTS_ID1 && id[2] != FTS_ID1_REV2))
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
	input_set_capability(ts->input, EV_KEY, KEY_BACK);
	input_set_capability(ts->input, EV_KEY, FTS_KEYCODE_RECENT);

	ret = input_mt_init_slots(ts->input, FTS_MAX_FINGERS,
				  INPUT_MT_DIRECT);
	if (ret)
		goto err_power;

	ret = input_register_device(ts->input);
	if (ret)
		goto err_power;

	ret = fts1ba90a_write_cmd(client, FTS_CMD_CLEAR_ALL_EVENT);
	if (ret)
		goto err_power;
	msleep(10);
	ret = fts1ba90a_write_cmd(client, FTS_CMD_SENSE_ON);
	if (ret)
		goto err_power;
	ret = fts1ba90a_write_cmd(client, FTS_CMD_KEY_SENSE_ON);
	if (ret)
		goto err_power;
	ret = fts1ba90a_write_cmd(client, FTS_CMD_FORCE_CALIBRATION);
	if (ret)
		goto err_power;

	ret = devm_request_threaded_irq(dev, client->irq, NULL,
					fts1ba90a_irq_thread,
					IRQF_ONESHOT,
					FTS_TS_DRV_NAME, ts);
	if (ret) {
		dev_err(dev, "failed to request IRQ %d: %d\n", client->irq, ret);
		goto err_power;
	}

	ret = fts1ba90a_interrupt_enable(client);
	if (ret)
		goto err_power;

	reg = FTS_READ_STATUS;
	if (!fts1ba90a_read_reg(client, &reg, 1, id, 4))
		dev_info(dev, "read status: %4ph\n", id);

	return 0;

err_power:
	fts1ba90a_power_ctrl(ts, false);
	return ret;
}

static void fts1ba90a_remove(struct i2c_client *client)
{
	struct fts1ba90a_data *ts = i2c_get_clientdata(client);

	fts1ba90a_write_cmd(client, FTS_CMD_SENSE_OFF);
	fts1ba90a_power_ctrl(ts, false);
}

static int fts1ba90a_suspend(struct device *dev)
{
	struct fts1ba90a_data *ts = dev_get_drvdata(dev);

	mutex_lock(&ts->lock);
	ts->suspended = true;
	mutex_unlock(&ts->lock);

	/* The threaded IRQ waits on ts->lock: never disable_irq() while
	 * holding it, otherwise suspend deadlocks against synchronize_irq().
	 */
	disable_irq(ts->client->irq);

	fts1ba90a_write_cmd(ts->client, FTS_CMD_SENSE_OFF);
	fts1ba90a_release_all_fingers(ts);
	fts1ba90a_power_ctrl(ts, false);

	return 0;
}

static int fts1ba90a_resume(struct device *dev)
{
	struct fts1ba90a_data *ts = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&ts->lock);
	ret = fts1ba90a_power_ctrl(ts, true);
	if (!ret) {
		fts1ba90a_system_reset(ts->client);
		ret = fts1ba90a_write_cmd(ts->client, FTS_CMD_CLEAR_ALL_EVENT);
		msleep(10);
		if (!ret)
			ret = fts1ba90a_write_cmd(ts->client, FTS_CMD_SENSE_ON);
		if (!ret)
			ret = fts1ba90a_write_cmd(ts->client,
						  FTS_CMD_KEY_SENSE_ON);
		if (!ret)
			ret = fts1ba90a_write_cmd(ts->client,
						  FTS_CMD_FORCE_CALIBRATION);
		if (!ret)
			ret = fts1ba90a_interrupt_enable(ts->client);
	}
	ts->suspended = false;
	enable_irq(ts->client->irq);
	mutex_unlock(&ts->lock);

	return ret;
}

static DEFINE_SIMPLE_DEV_PM_OPS(fts1ba90a_pm_ops,
				fts1ba90a_suspend, fts1ba90a_resume);

static const struct i2c_device_id fts1ba90a_id[] = {
	{ FTS_TS_DRV_NAME, 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, fts1ba90a_id);

static const struct of_device_id fts1ba90a_of_match[] = {
	{ .compatible = "stm,fts_touch" },
	{ }
};
MODULE_DEVICE_TABLE(of, fts1ba90a_of_match);

static struct i2c_driver fts1ba90a_driver = {
	.driver = {
		.name = FTS_TS_DRV_NAME,
		.of_match_table = fts1ba90a_of_match,
		.pm = pm_sleep_ptr(&fts1ba90a_pm_ops),
	},
	.probe = fts1ba90a_probe,
	.remove = fts1ba90a_remove,
	.id_table = fts1ba90a_id,
};
module_i2c_driver(fts1ba90a_driver);

MODULE_DESCRIPTION("STMicroelectronics FTS1BA90A Touchscreen Driver");
MODULE_LICENSE("GPL");
