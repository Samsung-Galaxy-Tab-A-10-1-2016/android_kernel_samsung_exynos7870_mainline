// SPDX-License-Identifier: GPL-2.0
/*
 * Silicon Mitus SM5703 Charger driver
 *
 * Written for Linux 6.18 power_supply + MFD regmap APIs using register
 * definitions from Samsung Exynos7870 3.18.140 kernel
 * (drivers/battery_v2/sm5703_charger.c and include/linux/mfd/sm5703_irq.h).
 */

#include <linux/gpio/consumer.h>
#include <linux/mfd/sm5703.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/workqueue.h>

struct sm5703_chg_data {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct gpio_desc *nchgen;
	struct delayed_work monitor_work;
	unsigned int last_status5;
};

static int sm5703_chg_get_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct sm5703_chg_data *chg = power_supply_get_drvdata(psy);
	unsigned int reg = 0, reg5 = 0, reg3 = 0;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = regmap_read(chg->regmap, SM5703_REG_STATUS5, &reg5);
		if (ret)
			return ret;
		val->intval = !!(reg5 & SM5703_STATUS5_VBUSOK);
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		ret = regmap_read(chg->regmap, SM5703_REG_STATUS5, &reg5);
		if (ret)
			return ret;
		ret = regmap_read(chg->regmap, SM5703_REG_STATUS3, &reg3);
		if (ret)
			return ret;
		if (reg3 & (SM5703_STATUS3_DONE | SM5703_STATUS3_TOPOFF))
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else if ((reg5 & SM5703_STATUS5_VBUSOK) &&
			 (reg3 & SM5703_STATUS3_CHGON))
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else if (reg5 & SM5703_STATUS5_VBUSOK)
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		return 0;
	case POWER_SUPPLY_PROP_HEALTH:
		ret = regmap_read(chg->regmap, SM5703_REG_STATUS5, &reg);
		if (ret)
			return ret;
		if (reg & SM5703_STATUS5_VBUSOVP)
			val->intval = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
		else if (reg & SM5703_STATUS5_VBUSUVLO)
			val->intval = POWER_SUPPLY_HEALTH_UNDERVOLTAGE;
		else if (reg & SM5703_STATUS5_VBUSOK)
			val->intval = POWER_SUPPLY_HEALTH_GOOD;
		else
			val->intval = POWER_SUPPLY_HEALTH_UNKNOWN;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		ret = regmap_read(chg->regmap, SM5703_REG_VBUSCNTL, &reg);
		if (ret)
			return ret;
		/* Stock sm5703_get_input_current_limit(): 100 + reg * 50 mA */
		val->intval = (100 + (reg & SM5703_VBUSLIMIT_MASK) * 50) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CHARGING_ENABLED:
		ret = regmap_read(chg->regmap, SM5703_REG_CNTL, &reg);
		if (ret)
			return ret;
		val->intval = (reg & SM5703_OP_MODE_MASK) == SM5703_OP_MODE_CHG_ON;
		return 0;
	default:
		return -EINVAL;
	}
}

static int sm5703_chg_set_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   const union power_supply_propval *val)
{
	struct sm5703_chg_data *chg = power_supply_get_drvdata(psy);
	unsigned int reg;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_CHARGING_ENABLED:
		ret = regmap_read(chg->regmap, SM5703_REG_CNTL, &reg);
		if (ret)
			return ret;
		reg &= ~SM5703_OP_MODE_MASK;
		reg |= val->intval ? SM5703_OP_MODE_CHG_ON :
				     SM5703_OP_MODE_SUSPEND;
		ret = regmap_write(chg->regmap, SM5703_REG_CNTL, reg);
		if (ret)
			return ret;
		/* nCHGEN is active low (logical high asserts the wire low). */
		gpiod_set_value(chg->nchgen, val->intval);
		return 0;
	default:
		return -EINVAL;
	}
}

static enum power_supply_property sm5703_chg_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_CHARGING_ENABLED,
};

static const struct power_supply_desc sm5703_chg_desc = {
	.name = "sm5703-charger",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = sm5703_chg_props,
	.num_properties = ARRAY_SIZE(sm5703_chg_props),
	.get_property = sm5703_chg_get_property,
	.set_property = sm5703_chg_set_property,
};

/* Notify userspace (health@2.1 / BatteryService) when VBUS appears or goes
 * away. Stock 3.18 did this via muic/vbus notifiers and sec_battery polling. */
static void sm5703_chg_monitor(struct work_struct *work)
{
	struct sm5703_chg_data *chg = container_of(to_delayed_work(work),
						    struct sm5703_chg_data,
						    monitor_work);
	unsigned int st5 = 0;

	if (!regmap_read(chg->regmap, SM5703_REG_STATUS5, &st5) &&
	    st5 != chg->last_status5) {
		chg->last_status5 = st5;
		struct power_supply *bat = power_supply_get_by_name("battery");

		pr_info("gtaxl-chg: STATUS5=0x%02x changed\n", st5);
		power_supply_changed(chg->psy);
		if (bat) {
			power_supply_changed(bat);
			power_supply_put(bat);
		}
	}
	schedule_delayed_work(&chg->monitor_work, msecs_to_jiffies(2000));
}

static void sm5703_chg_remove(struct platform_device *pdev)
{
	struct sm5703_chg_data *chg = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&chg->monitor_work);
}

static int sm5703_chg_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sm5703_dev *sm5703 = dev_get_drvdata(dev->parent);
	struct power_supply_config psy_cfg = {};
	struct sm5703_chg_data *chg;
	unsigned int reg = 0, st1 = 0, st3 = 0, st5 = 0, cntl = 0, vbus = 0;
	unsigned int chg2 = 0, chg3 = 0;
	int ret;

	if (!sm5703 || !sm5703->regmap)
		return -ENODEV;

	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = dev;
	chg->regmap = sm5703->regmap;
	platform_set_drvdata(pdev, chg);

	/* Stock sm5703_enable_charger_switch(): drive nCHGEN low to enable. */
	chg->nchgen = devm_gpiod_get(dev, "nchgen", GPIOD_OUT_HIGH);
	if (IS_ERR(chg->nchgen))
		return dev_err_probe(dev, PTR_ERR(chg->nchgen),
				     "failed to get nchgen gpio\n");

	/* Stock sm5703_set_input_current_limit(): 1000mA from VBUSCNTL. */
	ret = regmap_read(chg->regmap, SM5703_REG_VBUSCNTL, &reg);
	if (ret)
		return ret;
	reg &= ~SM5703_VBUSLIMIT_MASK;
	reg |= (1000 - 100) / 50;
	ret = regmap_write(chg->regmap, SM5703_REG_VBUSCNTL, reg);
	if (ret)
		return ret;

	/* Stock sm5703_set_fast_charging_current(): 1000mA -> (1000-100)/50.
	 * Stock sm5703_set_regulation_voltage(): 4300mV -> (4300-4120)/10. */
	ret = regmap_write(chg->regmap, SM5703_REG_CHGCNTL2, (1000 - 100) / 50);
	if (ret)
		return ret;
	ret = regmap_write(chg->regmap, SM5703_REG_CHGCNTL3, (4300 - 4120) / 10);
	if (ret)
		return ret;

	psy_cfg.drv_data = chg;
	psy_cfg.fwnode = of_fwnode_handle(dev->of_node);

	chg->psy = devm_power_supply_register(dev, &sm5703_chg_desc, &psy_cfg);
	if (IS_ERR(chg->psy))
		return dev_err_probe(dev, PTR_ERR(chg->psy),
				     "failed to register charger psy\n");

	/* TEMP D21: charger state for bring-up verification. */
	regmap_read(chg->regmap, SM5703_REG_STATUS1, &st1);
	regmap_read(chg->regmap, SM5703_REG_STATUS3, &st3);
	regmap_read(chg->regmap, SM5703_REG_STATUS5, &st5);
	regmap_read(chg->regmap, SM5703_REG_CNTL, &cntl);
	regmap_read(chg->regmap, SM5703_REG_VBUSCNTL, &vbus);
	regmap_read(chg->regmap, SM5703_REG_CHGCNTL2, &chg2);
	regmap_read(chg->regmap, SM5703_REG_CHGCNTL3, &chg3);
	pr_info("gtaxl-chg: STATUS1=0x%02x STATUS3=0x%02x STATUS5=0x%02x CNTL=0x%02x VBUSCNTL=0x%02x CHGCNTL2=0x%02x CHGCNTL3=0x%02x nCHGEN=%d\n",
		st1, st3, st5, cntl, vbus, chg2, chg3, gpiod_get_value(chg->nchgen));

	chg->last_status5 = st5;
	INIT_DELAYED_WORK(&chg->monitor_work, sm5703_chg_monitor);
	schedule_delayed_work(&chg->monitor_work, msecs_to_jiffies(2000));

	return 0;
}

static const struct of_device_id sm5703_chg_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_chg_of_match);

static struct platform_driver sm5703_chg_driver = {
	.driver = {
		.name = "sm5703-charger",
		.of_match_table = sm5703_chg_of_match,
	},
	.probe = sm5703_chg_probe,
	.remove = sm5703_chg_remove,
};
module_platform_driver(sm5703_chg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 Charger Driver");
MODULE_LICENSE("GPL");
