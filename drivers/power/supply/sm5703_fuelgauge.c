// SPDX-License-Identifier: GPL-2.0
/*
 * Silicon Mitus SM5703 Fuel Gauge driver
 *
 * Written for Linux 6.18 power_supply APIs using register definitions from
 * Samsung Exynos7870 3.18.140 kernel (drivers/battery_v2/sm5703_fuelgauge.c).
 */

#include <linux/i2c.h>
#include <linux/iio/consumer.h>
#include <linux/iio/types.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>

#define SM5703_FG_REG_DEVICE_ID		0x00
#define SM5703_FG_REG_CNTL		0x01
#define SM5703_FG_REG_INTFG		0x02
#define SM5703_FG_REG_STATUS		0x04
#define SM5703_FG_REG_SOC		0x05
#define SM5703_FG_REG_OCV		0x06
#define SM5703_FG_REG_VOLTAGE		0x07
#define SM5703_FG_REG_CURRENT		0x08
#define SM5703_FG_REG_TEMPERATURE	0x09

#define SM5703_FG_TEMP_MAX	32

struct sm5703_fg_data {
	struct i2c_client *client;
	struct power_supply *psy;
	struct iio_channel *temp_ch;
	u32 temp_adc[SM5703_FG_TEMP_MAX];
	int temp_data[SM5703_FG_TEMP_MAX];
	int temp_len;
};

static int sm5703_fg_read_word(struct i2c_client *client, u8 reg)
{
	/* The SM5703 register pairs are little-endian on this board: the stock
	 * 3.18 driver (drivers/battery/sm5703_fuelgauge.c,
	 * sm5703_fg_i2c_read_word) reads two bytes into a native u16 and notes
	 * "not use big endian". Swapping them made healthd read a random 0%
	 * capacity and trigger shutdown,thermal,battery during boot.
	 */
	return i2c_smbus_read_word_data(client, reg);
}

/* Stock 3.18 uses the AP thermistor ADC (adc-temp), not the FG internal
 * temperature register, for POWER_SUPPLY_PROP_TEMP. Convert raw ADC through
 * battery,temp_table_adc / battery,temp_table_data (0.1 C units). */
static int sm5703_fg_get_ap_temp(struct sm5703_fg_data *fg, int *raw_out)
{
	int raw, i, temp, ret;

	if (!fg->temp_ch || fg->temp_len < 2)
		return -ENODEV;
	/* iio_read_channel_raw() returns IIO_VAL_INT (not 0) on success. */
	ret = iio_read_channel_raw(fg->temp_ch, &raw);
	if (ret != IIO_VAL_INT)
		return ret < 0 ? ret : -EINVAL;
	*raw_out = raw;

	if (raw <= (int)fg->temp_adc[0])
		return fg->temp_data[0];
	if (raw >= (int)fg->temp_adc[fg->temp_len - 1])
		return fg->temp_data[fg->temp_len - 1];

	for (i = 1; i < fg->temp_len; i++) {
		if (raw <= (int)fg->temp_adc[i]) {
			int lo = fg->temp_adc[i - 1];
			int hi = fg->temp_adc[i];

			return fg->temp_data[i - 1] +
			       ((fg->temp_data[i] - fg->temp_data[i - 1]) *
				(raw - lo)) / (hi - lo);
		}
	}
	temp = fg->temp_data[fg->temp_len - 1];
	return temp;
}

static int sm5703_fg_get_property(struct power_supply *psy,
				  enum power_supply_property psp,
				  union power_supply_propval *val)
{
	struct sm5703_fg_data *fg = power_supply_get_drvdata(psy);
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
	case POWER_SUPPLY_PROP_HEALTH: {
		struct power_supply *chg_psy = power_supply_get_by_name("sm5703-charger");

		if (!chg_psy)
			return -ENODEV;
		ret = power_supply_get_property(chg_psy, psp, val);
		power_supply_put(chg_psy);
		return ret;
	}
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY: {
		int soc;

		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_SOC);
		if (ret < 0)
			return ret;
		/* 0.1% units (0..1000) in stock sm5703_get_soc() */
		soc = ((ret & 0xff00) >> 8) * 10 + ((ret & 0x00ff) * 10) / 256;
		val->intval = clamp_val(soc / 10, 0, 100);
		return 0;
	}
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
	case POWER_SUPPLY_PROP_VOLTAGE_OCV: {
		int mv;

		ret = sm5703_fg_read_word(fg->client, psp == POWER_SUPPLY_PROP_VOLTAGE_NOW ?
					  SM5703_FG_REG_VOLTAGE : SM5703_FG_REG_OCV);
		if (ret < 0)
			return ret;
		/* Stock sm5703_get_vbat()/sm5703_get_ocv(): 3 integer bits + 8
		 * fractional bits, in mV -> uV for power_supply. */
		mv = ((ret & 0x0700) >> 8) * 1000 + ((ret & 0x00ff) * 1000) / 256;
		val->intval = mv * 1000;
		return 0;
	}
	case POWER_SUPPLY_PROP_CURRENT_NOW: {
		int ma;

		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_CURRENT);
		if (ret < 0)
			return ret;
		/* Stock sm5703_get_curr(): 3 integer + 8 fractional bits in mA,
		 * sign in bit 15 -> uA for power_supply. */
		ma = ((ret & 0x0700) >> 8) * 1000 + ((ret & 0x00ff) * 1000) / 256;
		if (ret & 0x8000)
			ma = -ma;
		/* TEMP D21c: compare with ROM 3.18 i2c_block_data read */
		{
			u8 blk[2] = { 0, 0 };
			int br = i2c_smbus_read_i2c_block_data(fg->client,
					SM5703_FG_REG_CURRENT, 2, blk);

			pr_info_ratelimited("gtaxl-fg: CUR word=0x%04x blk=0x%02x%02x blkret=%d ma=%d\n",
					    ret, blk[0], blk[1], br, ma);
		}
		val->intval = ma * 1000;
		return 0;
	}
	case POWER_SUPPLY_PROP_TEMP: {
		int raw = 0, ap_temp = sm5703_fg_get_ap_temp(fg, &raw);
		int fg_raw, fg_temp;

		fg_raw = sm5703_fg_read_word(fg->client,
					     SM5703_FG_REG_TEMPERATURE);
		fg_temp = (fg_raw < 0) ? fg_raw :
			(((fg_raw & 0x7f00) >> 8) * 10 +
			 ((fg_raw & 0x00ff) * 10) / 256);
		if (ap_temp >= 0) {
			val->intval = ap_temp;
			/* TEMP D21: AP thermistor vs FG internal temperature */
			pr_info_ratelimited("gtaxl-fg: AP_TEMP adc=%d temp=%d fg_raw=0x%04x fg_temp=%d\n",
					    raw, ap_temp, fg_raw, fg_temp);
		} else {
			val->intval = fg_temp;
			pr_info_ratelimited("gtaxl-fg: FG_TEMP raw=0x%04x temp=%d (no AP ADC)\n",
					    fg_raw, fg_temp);
		}
		return 0;
	}
	case POWER_SUPPLY_PROP_CHARGING_ENABLED: {
		struct power_supply *chg_psy = power_supply_get_by_name("sm5703-charger");

		if (!chg_psy)
			return -ENODEV;
		ret = power_supply_get_property(chg_psy, psp, val);
		power_supply_put(chg_psy);
		return ret;
	}
	default:
		return -EINVAL;
	}
}

static int sm5703_fg_set_property(struct power_supply *psy,
				  enum power_supply_property psp,
				  const union power_supply_propval *val)
{
	struct power_supply *chg_psy;
	int ret;

	if (psp != POWER_SUPPLY_PROP_CHARGING_ENABLED)
		return -EINVAL;

	chg_psy = power_supply_get_by_name("sm5703-charger");
	if (!chg_psy)
		return -ENODEV;
	ret = power_supply_set_property(chg_psy, psp, val);
	power_supply_put(chg_psy);
	return ret;
}

static enum power_supply_property sm5703_fg_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_CHARGING_ENABLED,
};

static const struct power_supply_desc sm5703_fg_desc = {
	/* Expose the standard Android battery name so the health HAL
	 * and the vendor's power HAL find it without a shim.
	 */
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = sm5703_fg_props,
	.num_properties = ARRAY_SIZE(sm5703_fg_props),
	.get_property = sm5703_fg_get_property,
	.set_property = sm5703_fg_set_property,
};

static int sm5703_fg_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct power_supply_config psy_cfg = {};
	struct sm5703_fg_data *fg;
	int dev_id;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_WORD_DATA))
		return -ENODEV;

	fg = devm_kzalloc(dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;

	fg->client = client;
	i2c_set_clientdata(client, fg);

	dev_id = sm5703_fg_read_word(client, SM5703_FG_REG_DEVICE_ID);
	if (dev_id < 0)
		return dev_err_probe(dev, dev_id, "failed to read FG ID\n");

	fg->temp_len = of_property_count_u32_elems(dev->of_node,
						   "battery,temp_table_adc");
	if (fg->temp_len > SM5703_FG_TEMP_MAX ||
	    fg->temp_len != of_property_count_u32_elems(dev->of_node,
							"battery,temp_table_data"))
		fg->temp_len = 0;
	if (fg->temp_len > 0) {
		of_property_read_u32_array(dev->of_node, "battery,temp_table_adc",
					   fg->temp_adc, fg->temp_len);
		of_property_read_u32_array(dev->of_node, "battery,temp_table_data",
					   (u32 *)fg->temp_data, fg->temp_len);
	}
	fg->temp_ch = devm_iio_channel_get(dev, "adc-temp");
	if (IS_ERR(fg->temp_ch)) {
		dev_warn(dev, "no adc-temp channel (%ld), using FG temp\n",
			 PTR_ERR(fg->temp_ch));
		fg->temp_ch = NULL;
	}
	dev_info(dev, "AP temp channel=%s table=%d\n",
		 fg->temp_ch ? "ok" : "none", fg->temp_len);

	psy_cfg.drv_data = fg;
	psy_cfg.fwnode = of_fwnode_handle(dev->of_node);

	fg->psy = devm_power_supply_register(dev, &sm5703_fg_desc, &psy_cfg);
	if (IS_ERR(fg->psy))
		return dev_err_probe(dev, PTR_ERR(fg->psy),
				     "failed to register fuelgauge psy\n");

	dev_info(dev, "SM5703 fuelgauge probed (id=0x%04x)\n", dev_id);
	return 0;
}

static const struct i2c_device_id sm5703_fg_id[] = {
	{ "sm5703-fuelgauge", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sm5703_fg_id);

static const struct of_device_id sm5703_fg_of_match[] = {
	{ .compatible = "sm,sm5703" },
	{ .compatible = "siliconmitus,sm5703-fuelgauge" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_fg_of_match);

static struct i2c_driver sm5703_fg_driver = {
	.driver = {
		.name = "sm5703-fuelgauge",
		.of_match_table = sm5703_fg_of_match,
	},
	.probe = sm5703_fg_probe,
	.id_table = sm5703_fg_id,
};
module_i2c_driver(sm5703_fg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 Fuel Gauge Driver");
MODULE_LICENSE("GPL");
