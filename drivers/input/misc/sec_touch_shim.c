// SPDX-License-Identifier: GPL-2.0
/*
 * Legacy Samsung touch sysfs compatibility for Exynos7870 tablets.
 *
 * vendor.lineage.touch@1.0-service.samsung only registers its HIDL
 * interfaces when its 3.18-era sysfs nodes exist. On mainline 6.18 those
 * nodes are provided by the (out of scope) legacy touch panel driver, so
 * system_server blocks forever in IKeyDisabler.getService(). This shim
 * exposes the expected nodes so the HAL can register normally.
 */

#include <linux/class.h>
#include <linux/device.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>

static struct class *sec_class;
static struct device *touchkey_dev;
static struct device *tsp_dev;
static struct device *epen_dev;

static char cmd_result[64] = "OK\n";
static int touchkeys_enabled = 1;
static int epen_gestures;

static ssize_t touchkeys_enabled_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", touchkeys_enabled);
}

static ssize_t touchkeys_enabled_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	touchkeys_enabled = !!val;
	return count;
}
static DEVICE_ATTR(touchkeys_enabled, 0666,
		   touchkeys_enabled_show, touchkeys_enabled_store);

static ssize_t cmd_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	if (strstr(buf, "glove_mode") || strstr(buf, "gesture"))
		snprintf(cmd_result, sizeof(cmd_result), "OK\n");
	else
		snprintf(cmd_result, sizeof(cmd_result), "NG\n");
	return count;
}
static DEVICE_ATTR(cmd, 0666, NULL, cmd_store);

static ssize_t cmd_result_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s", cmd_result);
}
static DEVICE_ATTR(cmd_result, 0444, cmd_result_show, NULL);

static ssize_t cmd_list_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "glove_mode\ngesture\n");
}
static DEVICE_ATTR(cmd_list, 0444, cmd_list_show, NULL);

static ssize_t epen_gestures_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", epen_gestures);
}

static ssize_t epen_gestures_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	epen_gestures = val;
	return count;
}
static DEVICE_ATTR(epen_gestures, 0666,
		   epen_gestures_show, epen_gestures_store);

static int __init sec_touch_shim_init(void)
{
	int ret;

	sec_class = class_create("sec");
	if (IS_ERR(sec_class))
		return PTR_ERR(sec_class);

	touchkey_dev = device_create(sec_class, NULL, 0, NULL, "sec_touchkey");
	if (IS_ERR(touchkey_dev))
		return PTR_ERR(touchkey_dev);

	tsp_dev = device_create(sec_class, NULL, 0, NULL, "tsp");
	if (IS_ERR(tsp_dev))
		return PTR_ERR(tsp_dev);

	epen_dev = device_create(sec_class, NULL, 0, NULL, "sec_epen");
	if (IS_ERR(epen_dev))
		return PTR_ERR(epen_dev);

	ret = device_create_file(touchkey_dev, &dev_attr_touchkeys_enabled);
	if (ret)
		return ret;
	ret = device_create_file(tsp_dev, &dev_attr_cmd);
	if (ret)
		return ret;
	ret = device_create_file(tsp_dev, &dev_attr_cmd_result);
	if (ret)
		return ret;
	ret = device_create_file(tsp_dev, &dev_attr_cmd_list);
	if (ret)
		return ret;
	ret = device_create_file(epen_dev, &dev_attr_epen_gestures);
	if (ret)
		return ret;

	pr_info("sec_touch_shim: legacy Samsung touch sysfs nodes ready\n");
	return 0;
}

static void __exit sec_touch_shim_exit(void)
{
	device_remove_file(epen_dev, &dev_attr_epen_gestures);
	device_remove_file(tsp_dev, &dev_attr_cmd_list);
	device_remove_file(tsp_dev, &dev_attr_cmd_result);
	device_remove_file(tsp_dev, &dev_attr_cmd);
	device_remove_file(touchkey_dev, &dev_attr_touchkeys_enabled);
	device_destroy(sec_class, epen_dev->devt);
	device_destroy(sec_class, tsp_dev->devt);
	device_destroy(sec_class, touchkey_dev->devt);
	class_destroy(sec_class);
}

module_init(sec_touch_shim_init);
module_exit(sec_touch_shim_exit);

MODULE_DESCRIPTION("Legacy Samsung touch sysfs compatibility");
MODULE_LICENSE("GPL");
