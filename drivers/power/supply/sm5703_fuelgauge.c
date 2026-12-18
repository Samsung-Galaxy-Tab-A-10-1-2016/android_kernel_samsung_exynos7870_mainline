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
	int ret = i2c_smbus_read_word_data(client, reg);

	if (ret < 0)
		return ret;

	return swab16(ret);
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
	case POWER_SUPPLY_PROP_CAPACITY:
		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_SOC);
		if (ret < 0)
			return ret;
		val->intval = clamp_val((ret >> 8) & 0xFF, 0, 100);
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_VOLTAGE);
		if (ret < 0)
			return ret;
		/* 8.8 fixed point in mV -> uV */
		val->intval = ((ret >> 8) * 1000) + (((ret & 0xFF) * 1000) / 256);
		val->intval *= 1000;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_OCV);
		if (ret < 0)
			return ret;
		val->intval = (((ret >> 8) * 1000) + (((ret & 0xFF) * 1000) / 256)) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_CURRENT);
		if (ret < 0)
			return ret;
		val->intval = (s16)ret * 1000;
		return 0;
	case POWER_SUPPLY_PROP_TEMP:
		ret = sm5703_fg_read_word(fg->client, SM5703_FG_REG_TEMPERATURE);
		if (ret < 0)
			return ret;
		/* tenths of degree C */
		val->intval = ((s8)(ret >> 8)) * 10;
		return 0;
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
