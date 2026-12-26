// SPDX-License-Identifier: GPL-2.0
/*
 * Rear torch of the Galaxy Tab A 10.1 on the SM5703 flash LED output, with
 * the sysfs ABI of the stock Samsung camera HAL:
 * /sys/class/camera/flash/rear_torch_flash
 *
 * The LED is switched through the movie mode bits of the chip. The enable
 * pins used by the vendor kernel are not touched.
 */
#include <linux/device.h>
#include <linux/err.h>
#include <linux/kstrtox.h>
#include <linux/mfd/sm5703.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/soc/samsung/gtaxl-camera.h>
#include <linux/sysfs.h>

/* register values from the vendor 3.18 sm5703_fled and charger drivers */
#define FLEDCNTL1		0x14
#define FLEDCNTL1_IDLE		0x1c	/* abs. timer 1.6 s, LED off */
#define FLEDCNTL1_MOVIE		0x01
#define FLEDCNTL2		0x15
#define FLEDCNTL2_IDLE		0x94
#define FLEDCNTL4		0x17
#define FLEDCNTL4_IMLED		0x1f
#define FLEDCNTL6		0x19
#define FLEDCNTL6_BSTOUT	0x0f
#define FLEDCNTL6_BSTOUT_4V5	0x05

/* 10 mA + 10 mA per step; the vendor kernel uses 60 mA for this file */
#define TORCH_CURRENT		((60 - 10) / 10)

struct gtaxl_torch {
	struct regmap *regmap;
	struct device *flash;
	struct mutex lock;	/* serializes on/off and the fields below */
	unsigned int saved_mode;
	bool boosted;
	bool on;
};

static int gtaxl_torch_off(struct gtaxl_torch *torch)
{
	int ret;

	ret = regmap_write(torch->regmap, FLEDCNTL1, FLEDCNTL1_IDLE);
	if (ret)
		return ret;

	if (torch->boosted) {
		ret = regmap_update_bits(torch->regmap, SM5703_REG_CNTL,
					 SM5703_OP_MODE_MASK,
					 torch->saved_mode);
		if (ret)
			return ret;
		torch->boosted = false;
	}

	torch->on = false;
	return 0;
}

/* Without VBUS the LED supply has to come from the boost converter */
static int gtaxl_torch_supply(struct gtaxl_torch *torch)
{
	unsigned int status, cntl;
	int ret;

	ret = regmap_read(torch->regmap, SM5703_REG_STATUS5, &status);
	if (ret)
		return ret;
	ret = regmap_read(torch->regmap, SM5703_REG_CNTL, &cntl);
	if (ret)
		return ret;

	cntl &= SM5703_OP_MODE_MASK;
	if ((status & SM5703_STATUS5_VBUSOK) || cntl == SM5703_OP_MODE_USB_OTG)
		return 0;

	ret = regmap_update_bits(torch->regmap, FLEDCNTL6, FLEDCNTL6_BSTOUT,
				 FLEDCNTL6_BSTOUT_4V5);
	if (ret)
		return ret;

	if (!torch->boosted)
		torch->saved_mode = cntl;
	torch->boosted = true;

	return regmap_update_bits(torch->regmap, SM5703_REG_CNTL,
				  SM5703_OP_MODE_MASK,
				  SM5703_OP_MODE_FLASH_BOOST);
}

static int gtaxl_torch_on(struct gtaxl_torch *torch)
{
	int ret;

	ret = gtaxl_torch_supply(torch);
	if (ret)
		goto err;
	ret = regmap_update_bits(torch->regmap, FLEDCNTL4, FLEDCNTL4_IMLED,
				 TORCH_CURRENT);
	if (ret)
		goto err;
	ret = regmap_write(torch->regmap, FLEDCNTL2, FLEDCNTL2_IDLE);
	if (ret)
		goto err;
	ret = regmap_write(torch->regmap, FLEDCNTL1,
			   FLEDCNTL1_IDLE | FLEDCNTL1_MOVIE);
	if (ret)
		goto err;

	torch->on = true;
	return 0;

err:
	gtaxl_torch_off(torch);
	return ret;
}

static ssize_t rear_torch_flash_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct gtaxl_torch *torch = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", torch->on);
}

static ssize_t rear_torch_flash_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct gtaxl_torch *torch = dev_get_drvdata(dev);
	bool on;
	int ret;

	ret = kstrtobool(buf, &on);
	if (ret)
		return ret;

	mutex_lock(&torch->lock);
	ret = on ? gtaxl_torch_on(torch) : gtaxl_torch_off(torch);
	mutex_unlock(&torch->lock);

	return ret ? ret : count;
}

/* the HAL opens the file with "w+", so it has to be readable as well */
static DEVICE_ATTR_RW(rear_torch_flash);

static struct attribute *flash_attrs[] = {
	&dev_attr_rear_torch_flash.attr,
	NULL
};
ATTRIBUTE_GROUPS(flash);

static int gtaxl_torch_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sm5703_dev *sm5703 = dev_get_drvdata(dev->parent);
	struct gtaxl_torch *torch;
	struct class *cls;
	int ret;

	/* the MFD core creates this device even without a DT node */
	if (!dev->of_node || !sm5703 || !sm5703->regmap)
		return -ENODEV;

	cls = gtaxl_camera_class();
	if (!cls)
		return -EPROBE_DEFER;

	torch = devm_kzalloc(dev, sizeof(*torch), GFP_KERNEL);
	if (!torch)
		return -ENOMEM;
	torch->regmap = sm5703->regmap;
	mutex_init(&torch->lock);

	ret = gtaxl_torch_off(torch);
	if (ret)
		return dev_err_probe(dev, ret, "failed to reset the LED\n");

	torch->flash = device_create_with_groups(cls, dev, 0, torch,
						 flash_groups, "flash");
	if (IS_ERR(torch->flash))
		return PTR_ERR(torch->flash);

	platform_set_drvdata(pdev, torch);
	return 0;
}

static void gtaxl_torch_shutdown(struct platform_device *pdev)
{
	struct gtaxl_torch *torch = platform_get_drvdata(pdev);

	if (!torch)
		return;

	mutex_lock(&torch->lock);
	gtaxl_torch_off(torch);
	mutex_unlock(&torch->lock);
}

static void gtaxl_torch_remove(struct platform_device *pdev)
{
	struct gtaxl_torch *torch = platform_get_drvdata(pdev);

	device_unregister(torch->flash);
	gtaxl_torch_shutdown(pdev);
}

static const struct of_device_id gtaxl_torch_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-fled" },
	{ }
};
MODULE_DEVICE_TABLE(of, gtaxl_torch_of_match);

static struct platform_driver gtaxl_torch_driver = {
	.probe = gtaxl_torch_probe,
	.remove = gtaxl_torch_remove,
	.shutdown = gtaxl_torch_shutdown,
	.driver = {
		.name = "sm5703-fled",
		.of_match_table = gtaxl_torch_of_match,
	},
};
builtin_platform_driver(gtaxl_torch_driver);
