// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung SEC vibrator driver for Exynos7870 tablets.
 *
 * Rewritten from the 3.18 kernel drivers/motor/sec_vib.c for Linux 6.18,
 * keeping the legacy /sys/class/timed_output/vibrator/enable interface.
 */

#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

struct sec_vib {
	struct device *dev;
	struct regulator *reg;
	struct hrtimer timer;
	struct work_struct work;
	struct device *cdev;
	int max_timeout;
	struct gpio_desc *gpio_en;
	bool enabled;
	spinlock_t lock;
};

static struct class *timed_output_class;

static void sec_vib_set(struct sec_vib *vib, bool on)
{
	unsigned long flags;

	spin_lock_irqsave(&vib->lock, flags);
	if (vib->enabled == on) {
		spin_unlock_irqrestore(&vib->lock, flags);
		return;
	}
	vib->enabled = on;
	spin_unlock_irqrestore(&vib->lock, flags);

	if (on) {
		if (!IS_ERR(vib->reg))
			regulator_enable(vib->reg);
		if (vib->gpio_en)
			gpiod_set_value(vib->gpio_en, 1);
	} else {
		if (!IS_ERR(vib->reg))
			regulator_disable(vib->reg);
		if (vib->gpio_en)
			gpiod_set_value(vib->gpio_en, 0);
	}
}

static void sec_vib_work(struct work_struct *work)
{
	struct sec_vib *vib = container_of(work, struct sec_vib, work);
	sec_vib_set(vib, false);
}

static enum hrtimer_restart sec_vib_timer(struct hrtimer *timer)
{
	struct sec_vib *vib = container_of(timer, struct sec_vib, timer);
	schedule_work(&vib->work);
	return HRTIMER_NORESTART;
}

static void sec_vib_start(struct sec_vib *vib, int timeout)
{
	if (timeout <= 0)
		return;
	if (timeout > vib->max_timeout)
		timeout = vib->max_timeout;

	hrtimer_cancel(&vib->timer);
	cancel_work_sync(&vib->work);
	sec_vib_set(vib, true);
	hrtimer_start(&vib->timer, ms_to_ktime(timeout), HRTIMER_MODE_REL);
}

static ssize_t enable_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct sec_vib *vib = dev_get_drvdata(dev);
	int timeout;

	if (kstrtoint(buf, 10, &timeout))
		return -EINVAL;

	if (timeout > 0)
		sec_vib_start(vib, timeout);
	else
		sec_vib_set(vib, false);

	return count;
}

/* AOSP's vibrator.default.so probes this node with open(O_RDWR); a
 * write-only attribute makes the HAL think the device is absent (-ENODEV)
 * and system_server then blocks forever waiting for IVibrator/default. */
static ssize_t enable_show(struct device *dev, struct device_attribute *attr,
                           char *buf)
{
	struct sec_vib *vib = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", vib->enabled ? 1 : 0);
}

static DEVICE_ATTR(enable, 0664, enable_show, enable_store);

static int sec_vib_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sec_vib *vib;
	int ret;

	vib = devm_kzalloc(dev, sizeof(*vib), GFP_KERNEL);
	if (!vib)
		return -ENOMEM;

	vib->dev = dev;
	vib->max_timeout = 10000;
	spin_lock_init(&vib->lock);
	platform_set_drvdata(pdev, vib);

	of_property_read_u32(dev->of_node, "sec_vib,max_timeout", &vib->max_timeout);

	vib->reg = devm_regulator_get_optional(dev, "vibrator");
	if (IS_ERR(vib->reg) && PTR_ERR(vib->reg) != -ENODEV)
		return PTR_ERR(vib->reg);

	vib->gpio_en = devm_gpiod_get_optional(dev, "sec_vib,ldo_en",
					      GPIOD_OUT_LOW);
	if (IS_ERR(vib->gpio_en))
		return dev_err_probe(dev, PTR_ERR(vib->gpio_en),
				     "failed to get vibrator GPIO\n");

	hrtimer_setup(&vib->timer, sec_vib_timer, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL);
	INIT_WORK(&vib->work, sec_vib_work);

	if (!timed_output_class) {
		timed_output_class = class_create("timed_output");
		if (IS_ERR(timed_output_class))
			return PTR_ERR(timed_output_class);
	}

	vib->cdev = device_create(timed_output_class, dev, 0, vib, "vibrator");
	if (IS_ERR(vib->cdev)) {
		dev_err(dev, "failed to create timed_output device\n");
		return PTR_ERR(vib->cdev);
	}

	ret = device_create_file(vib->cdev, &dev_attr_enable);
	if (ret) {
		device_destroy(timed_output_class, vib->cdev->devt);
		return ret;
	}

	dev_info(dev, "SEC vibrator ready (max %d ms)\n", vib->max_timeout);
	return 0;
}

static void sec_vib_remove(struct platform_device *pdev)
{
	struct sec_vib *vib = platform_get_drvdata(pdev);

	hrtimer_cancel(&vib->timer);
	cancel_work_sync(&vib->work);
	sec_vib_set(vib, false);
	device_remove_file(vib->cdev, &dev_attr_enable);
	device_destroy(timed_output_class, vib->cdev->devt);
}

static const struct of_device_id sec_vib_of_match[] = {
	{ .compatible = "sec_vib" },
	{ }
};
MODULE_DEVICE_TABLE(of, sec_vib_of_match);

static struct platform_driver sec_vib_driver = {
	.driver = {
		.name = "sec_vib",
		.of_match_table = sec_vib_of_match,
	},
	.probe = sec_vib_probe,
	.remove = sec_vib_remove,
};
module_platform_driver(sec_vib_driver);

MODULE_DESCRIPTION("Samsung SEC vibrator");
MODULE_LICENSE("GPL");
