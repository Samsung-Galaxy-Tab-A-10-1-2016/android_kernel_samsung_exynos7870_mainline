// SPDX-License-Identifier: GPL-2.0
/*
 * Silicon Mitus SM5703 Charger driver
 *
 * Written for Linux 6.18 power_supply + MFD regmap APIs using register
 * definitions from Samsung Exynos7870 3.18.140 kernel.
 */

#include <linux/mfd/sm5703.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>

struct sm5703_chg_data {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
};

static int sm5703_chg_get_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct sm5703_chg_data *chg = power_supply_get_drvdata(psy);
	unsigned int reg = 0;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = regmap_read(chg->regmap, SM5703_REG_STATUS1, &reg);
		if (ret)
			return ret;
		val->intval = !!(reg & BIT(0));
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		ret = regmap_read(chg->regmap, SM5703_REG_CNTL, &reg);
		if (ret)
			return ret;
		if ((reg & SM5703_OP_MODE_MASK) == SM5703_OP_MODE_CHG_ON)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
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
		reg |= val->intval ? SM5703_OP_MODE_CHG_ON : SM5703_OP_MODE_SUSPEND;
		return regmap_write(chg->regmap, SM5703_REG_CNTL, reg);
	default:
		return -EINVAL;
	}
}

static enum power_supply_property sm5703_chg_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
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

static int sm5703_chg_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sm5703_dev *sm5703 = dev_get_drvdata(dev->parent);
	struct power_supply_config psy_cfg = {};
	struct sm5703_chg_data *chg;

	if (!sm5703 || !sm5703->regmap)
		return -ENODEV;

	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = dev;
	chg->regmap = sm5703->regmap;
	platform_set_drvdata(pdev, chg);

	psy_cfg.drv_data = chg;
	psy_cfg.fwnode = of_fwnode_handle(dev->of_node);

	chg->psy = devm_power_supply_register(dev, &sm5703_chg_desc, &psy_cfg);
	if (IS_ERR(chg->psy))
		return dev_err_probe(dev, PTR_ERR(chg->psy),
				     "failed to register charger psy\n");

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
};
module_platform_driver(sm5703_chg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 Charger Driver");
MODULE_LICENSE("GPL");
