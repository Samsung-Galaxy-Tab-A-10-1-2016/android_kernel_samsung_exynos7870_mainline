// SPDX-License-Identifier: GPL-2.0
/*
 * SM5703 LDO/BUCK regulator driver for Exynos7870 tablets.
 *
 * Minimal port of the Samsung 3.18 drivers/regulator/sm5703_regulator.c
 * to Linux 6.18 regulator and regmap APIs.
 */

#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/mfd/sm5703.h>

#define SM5703_LDO_VOLTAGES	{ 1500000, 1800000, 2600000, 2800000, \
				  3000000, 3300000, 3300000, 3300000 }
#define SM5703_BUCK_VOLTAGES	{ 1000000, 1000000, 1000000, 1200000, \
				  1200000, 1300000, 1500000, 1800000, \
				  2000000, 2200000, 2400000, 2700000, \
				  3000000, 3300000, 3500000, 3600000, \
				  3700000, 3800000, 3900000, 4000000 }

static const unsigned int sm5703_ldo_voltages[] = SM5703_LDO_VOLTAGES;
static const unsigned int sm5703_buck_voltages[] = SM5703_BUCK_VOLTAGES;

struct sm5703_reg {
	struct device *dev;
	struct regmap *regmap;
	struct regulator_desc desc;
	struct regulator_dev *rdev;
	u8 en_reg;
	u8 en_mask;
	u8 vol_reg;
	u8 vol_mask;
};

static int sm5703_reg_enable(struct regulator_dev *rdev)
{
	struct sm5703_reg *reg = rdev_get_drvdata(rdev);
	return regmap_update_bits(reg->regmap, reg->en_reg, reg->en_mask, reg->en_mask);
}

static int sm5703_reg_disable(struct regulator_dev *rdev)
{
	struct sm5703_reg *reg = rdev_get_drvdata(rdev);
	return regmap_update_bits(reg->regmap, reg->en_reg, reg->en_mask, 0);
}

static int sm5703_reg_is_enabled(struct regulator_dev *rdev)
{
	struct sm5703_reg *reg = rdev_get_drvdata(rdev);
	unsigned int val;
	int ret = regmap_read(reg->regmap, reg->en_reg, &val);
	if (ret)
		return ret;
	return !!(val & reg->en_mask);
}

static int sm5703_reg_set_voltage_sel(struct regulator_dev *rdev, unsigned int sel)
{
	struct sm5703_reg *reg = rdev_get_drvdata(rdev);
	return regmap_update_bits(reg->regmap, reg->vol_reg, reg->vol_mask,
				  sel << __ffs(reg->vol_mask));
}

static int sm5703_reg_get_voltage_sel(struct regulator_dev *rdev)
{
	struct sm5703_reg *reg = rdev_get_drvdata(rdev);
	unsigned int val;
	int ret = regmap_read(reg->regmap, reg->vol_reg, &val);
	if (ret)
		return ret;
	return (val & reg->vol_mask) >> __ffs(reg->vol_mask);
}

static const struct regulator_ops sm5703_reg_ops = {
	.enable = sm5703_reg_enable,
	.disable = sm5703_reg_disable,
	.is_enabled = sm5703_reg_is_enabled,
	.set_voltage_sel = sm5703_reg_set_voltage_sel,
	.get_voltage_sel = sm5703_reg_get_voltage_sel,
	.list_voltage = regulator_list_voltage_table,
};

static int sm5703_reg_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sm5703_dev *mfd;
	struct sm5703_reg *reg;
	struct regulator_config config = { };
	const char *name;
	u32 min_uV = 0, max_uV = 0;
	u8 en_reg, en_mask, vol_reg, vol_mask;
	const unsigned int *table;
	int n_voltages;

	mfd = dev_get_drvdata(dev->parent);
	if (!mfd || !mfd->regmap)
		return dev_err_probe(dev, -ENODEV, "SM5703 MFD regmap unavailable\n");

	of_property_read_string(dev->of_node, "regulator-name", &name);
	of_property_read_u32(dev->of_node, "regulator-min-microvolt", &min_uV);
	of_property_read_u32(dev->of_node, "regulator-max-microvolt", &max_uV);

	if (of_device_is_compatible(dev->of_node, "siliconmitus,sm5703-ldo1")) {
		en_reg = SM5703_REG_LDOOUT1CNTL; en_mask = BIT(3);
		vol_reg = SM5703_REG_LDOOUT1CNTL; vol_mask = 0x07;
		table = sm5703_ldo_voltages; n_voltages = ARRAY_SIZE(sm5703_ldo_voltages);
	} else if (of_device_is_compatible(dev->of_node, "siliconmitus,sm5703-ldo2")) {
		en_reg = SM5703_REG_LDOOUT2CNTL; en_mask = BIT(3);
		vol_reg = SM5703_REG_LDOOUT2CNTL; vol_mask = 0x07;
		table = sm5703_ldo_voltages; n_voltages = ARRAY_SIZE(sm5703_ldo_voltages);
	} else if (of_device_is_compatible(dev->of_node, "siliconmitus,sm5703-ldo3")) {
		en_reg = SM5703_REG_LDOOUT3CNTL; en_mask = BIT(3);
		vol_reg = SM5703_REG_LDOOUT3CNTL; vol_mask = 0x07;
		table = sm5703_ldo_voltages; n_voltages = ARRAY_SIZE(sm5703_ldo_voltages);
	} else {
		en_reg = SM5703_REG_BUCKCNTL; en_mask = BIT(6);
		vol_reg = SM5703_REG_BUCKCNTL; vol_mask = 0x1f;
		table = sm5703_buck_voltages; n_voltages = ARRAY_SIZE(sm5703_buck_voltages);
	}

	reg = devm_kzalloc(dev, sizeof(*reg), GFP_KERNEL);
	if (!reg)
		return -ENOMEM;

	reg->dev = dev;
	reg->regmap = mfd->regmap;
	reg->en_reg = en_reg;
	reg->en_mask = en_mask;
	reg->vol_reg = vol_reg;
	reg->vol_mask = vol_mask;

	reg->desc.name = name ? name : dev_name(dev);
	reg->desc.type = REGULATOR_VOLTAGE;
	reg->desc.owner = THIS_MODULE;
	reg->desc.ops = &sm5703_reg_ops;
	reg->desc.n_voltages = n_voltages;
	reg->desc.volt_table = table;
	reg->desc.min_uV = min_uV;
	reg->desc.max_uV = max_uV;

	config.dev = dev;
	config.driver_data = reg;
	config.of_node = dev->of_node;

	reg->rdev = devm_regulator_register(dev, &reg->desc, &config);
	if (IS_ERR(reg->rdev))
		return dev_err_probe(dev, PTR_ERR(reg->rdev), "failed to register regulator\n");

	return 0;
}

static const struct of_device_id sm5703_reg_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-ldo1" },
	{ .compatible = "siliconmitus,sm5703-ldo2" },
	{ .compatible = "siliconmitus,sm5703-ldo3" },
	{ .compatible = "siliconmitus,sm5703-buck" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_reg_of_match);

static struct platform_driver sm5703_reg_driver = {
	.driver = {
		.name = "sm5703-regulator",
		.of_match_table = sm5703_reg_of_match,
	},
	.probe = sm5703_reg_probe,
};
module_platform_driver(sm5703_reg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 regulators");
MODULE_LICENSE("GPL");
