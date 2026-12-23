// SPDX-License-Identifier: GPL-2.0
/*
 * Silicon Mitus SM5703 Fuel Gauge driver
 *
 * Written for Linux 6.18 power_supply APIs using register definitions from
 * Samsung Exynos7870 3.18.140 kernel (drivers/battery_v2/sm5703_fuelgauge.c).
 */

#include <linux/i2c.h>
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

struct sm5703_fg_data {
	struct i2c_client *client;
	struct power_supply *psy;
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
		val->intval = ma * 1000;
		return 0;
	}
	case POWER_SUPPLY_PROP_TEMP: {
		int temp;

		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_TEMPERATURE);
		if (ret < 0)
			return ret;
		/* Stock sm5703_get_temperature(): 7 integer + 8 fractional bits,
		 * sign in bit 15, in tenths of degree C. */
		temp = ((ret & 0x7f00) >> 8) * 10 + ((ret & 0x00ff) * 10) / 256;
		if (ret & 0x8000)
			temp = -temp;
		val->intval = temp;
		/* TEMP D21: raw word to compare against 3.18 temperature */
		pr_info_ratelimited("gtaxl-fg: TEMP raw=0x%04x temp=%d\n",
				    ret, temp);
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
