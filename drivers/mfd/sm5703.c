// SPDX-License-Identifier: GPL-2.0
/*
 * Silicon Mitus SM5703 MFD core driver
 *
 * Written for Linux 6.18 APIs using register/cell definitions from the
 * Samsung Exynos7870 3.18.140 kernel.
 */

#include <linux/i2c.h>
#include <linux/mfd/core.h>
#include <linux/mfd/sm5703.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>

static const struct regmap_config sm5703_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x6F,
};

static const struct mfd_cell sm5703_devs[] = {
	{
		.name = "sm5703-charger",
		.of_compatible = "siliconmitus,sm5703-charger",
	},
	{
		.name = "sm5703-fled",
		.of_compatible = "siliconmitus,sm5703-fled",
	},
	{
		.name = "sm5703-regulator",
		.of_compatible = "siliconmitus,sm5703-ldo1",
	},
	{
		.name = "sm5703-regulator",
		.of_compatible = "siliconmitus,sm5703-ldo2",
	},
	{
		.name = "sm5703-regulator",
		.of_compatible = "siliconmitus,sm5703-ldo3",
	},
	{
		.name = "sm5703-regulator",
		.of_compatible = "siliconmitus,sm5703-buck",
	},
};

static int sm5703_mfd_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct sm5703_dev *sm5703;
	unsigned int dev_id = 0;
	int ret;

	sm5703 = devm_kzalloc(dev, sizeof(*sm5703), GFP_KERNEL);
	if (!sm5703)
		return -ENOMEM;

	sm5703->dev = dev;
	sm5703->i2c = client;
	sm5703->irq = client->irq;
	i2c_set_clientdata(client, sm5703);

	sm5703->regmap = devm_regmap_init_i2c(client, &sm5703_regmap_config);
	if (IS_ERR(sm5703->regmap))
		return dev_err_probe(dev, PTR_ERR(sm5703->regmap),
				     "failed to init regmap\n");

	ret = regmap_read(sm5703->regmap, SM5703_REG_DEVICE_ID, &dev_id);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read device ID\n");

	dev_info(dev, "SM5703 MFD detected (id=0x%02x)\n", dev_id);

	return devm_mfd_add_devices(dev, PLATFORM_DEVID_NONE, sm5703_devs,
				    ARRAY_SIZE(sm5703_devs), NULL, 0, NULL);
}

static const struct i2c_device_id sm5703_mfd_id[] = {
	{ "sm5703mfd", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sm5703_mfd_id);

static const struct of_device_id sm5703_mfd_of_match[] = {
	{ .compatible = "siliconmitus,sm5703mfd" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_mfd_of_match);

static struct i2c_driver sm5703_mfd_driver = {
	.driver = {
		.name = "sm5703-mfd",
		.of_match_table = sm5703_mfd_of_match,
	},
	.probe = sm5703_mfd_probe,
	.id_table = sm5703_mfd_id,
};
module_i2c_driver(sm5703_mfd_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 MFD Core Driver");
MODULE_LICENSE("GPL");
