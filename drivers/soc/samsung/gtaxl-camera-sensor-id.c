// SPDX-License-Identifier: GPL-2.0
/*
 * Sensor ID sysfs ABI expected by the stock Samsung camera HAL:
 * /sys/class/camera/{rear,front}/{rear,front}_sensorid
 *
 * The IDs come from DT. No sensor is probed and no capture is possible.
 */
#include <linux/device.h>
#include <linux/err.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/soc/samsung/gtaxl-camera.h>
#include <linux/sysfs.h>

static u32 rear_id, front_id;
static struct class *camera_class;

struct class *gtaxl_camera_class(void)
{
	return READ_ONCE(camera_class);
}

static ssize_t rear_sensorid_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", rear_id);
}
static DEVICE_ATTR_RO(rear_sensorid);

static ssize_t front_sensorid_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", front_id);
}
static DEVICE_ATTR_RO(front_sensorid);

/*
 * The HAL splits these on spaces and crashes on an empty read. Stock reads
 * the rear string from the module EEPROM, which is not accessible here.
 */
static ssize_t rear_camfw_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "UNKNOWN UNKNOWN\n");
}
static DEVICE_ATTR_RO(rear_camfw);

/* stock format for a front sensor without EEPROM: "<sensor name> N" */
static ssize_t front_camfw_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "SR259 N\n");
}
static DEVICE_ATTR_RO(front_camfw);

static struct attribute *rear_attrs[] = {
	&dev_attr_rear_sensorid.attr,
	&dev_attr_rear_camfw.attr,
	NULL
};
static struct attribute *front_attrs[] = {
	&dev_attr_front_sensorid.attr,
	&dev_attr_front_camfw.attr,
	NULL
};
ATTRIBUTE_GROUPS(rear);
ATTRIBUTE_GROUPS(front);

static int gtaxl_camera_id_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct device *rear, *front;
	struct class *cls;
	int ret;

	ret = of_property_read_u32(np, "samsung,rear-sensor-id", &rear_id);
	if (ret)
		return ret;
	ret = of_property_read_u32(np, "samsung,front-sensor-id", &front_id);
	if (ret)
		return ret;

	cls = class_create("camera");
	if (IS_ERR(cls))
		return PTR_ERR(cls);

	rear = device_create_with_groups(cls, NULL, 0, NULL,
					 rear_groups, "rear");
	if (IS_ERR(rear)) {
		ret = PTR_ERR(rear);
		goto err_class;
	}

	front = device_create_with_groups(cls, NULL, 0, NULL,
					  front_groups, "front");
	if (IS_ERR(front)) {
		ret = PTR_ERR(front);
		goto err_rear;
	}

	WRITE_ONCE(camera_class, cls);
	return 0;

err_rear:
	device_unregister(rear);
err_class:
	class_destroy(cls);
	return ret;
}

static const struct of_device_id gtaxl_camera_id_of_match[] = {
	{ .compatible = "samsung,gtaxl-camera-sensor-id" },
	{ }
};

static struct platform_driver gtaxl_camera_id_driver = {
	.probe = gtaxl_camera_id_probe,
	.driver = {
		.name = "gtaxl-camera-sensor-id",
		.of_match_table = gtaxl_camera_id_of_match,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(gtaxl_camera_id_driver);
