// SPDX-License-Identifier: GPL-2.0
/*
 * TEMPORARY gtaxl boot diagnostic (remove with CONFIG_GTAXL_BOOT_TRACE).
 *
 * The tablet has no UART and the framebuffer log scrolls too fast, so keep an
 * exact copy of the printk ring on a raw partition that TWRP can read:
 *   adb exec-out dd if=/dev/block/mmcblk0p11 bs=4096 count=130 > gtaxl.log
 * Layout: 512-byte header ("GTAXLLOG\nlen=N\nT=ms\nrun=N\n", zero padded)
 * followed by N bytes of text. THIS OVERWRITES THE FIRST ~512 KiB OF THE
 * "OTA" PARTITION (mmcblk0p11), which LineageOS does not use.
 *
 * Written (a) every 3 s for the first 30 minutes, so a hang or a manual hard
 * reset still leaves the log, and (b) from a reboot notifier, which runs before
 * device_shutdown() has stopped the eMMC. A panic dump is not attempted: block
 * I/O is impossible there.
 */
#include <linux/blkdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kmsg_dump.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/reboot.h>
#include <linux/sched/clock.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>

#define GTAXL_LOGPART	"mmcblk0p11"
#define GTAXL_HDR	512
#define GTAXL_BUFSZ	(512 * 1024)
#define GTAXL_PERIOD	(3 * HZ)
#define GTAXL_MAXRUNS	600

static char *gtaxl_buf;
static unsigned int gtaxl_runs;
static DEFINE_MUTEX(gtaxl_lock);

static int gtaxl_logdump_once(void)
{
	struct kmsg_dump_iter iter;
	struct device *d;
	struct file *f;
	size_t len = 0;
	loff_t pos = 0;
	ssize_t w;
	dev_t devt;
	int ret = 0;

	if (!gtaxl_buf)
		return -ENOMEM;
	d = class_find_device_by_name(&block_class, GTAXL_LOGPART);
	if (!d)
		return -ENODEV;
	devt = d->devt;
	put_device(d);

	mutex_lock(&gtaxl_lock);
	f = bdev_file_open_by_dev(devt, BLK_OPEN_WRITE, NULL, NULL);
	if (IS_ERR(f)) {
		ret = PTR_ERR(f);
		goto unlock;
	}
	if (bdev_nr_bytes(file_bdev(f)) < GTAXL_BUFSZ) {
		ret = -ENOSPC;
		goto close;
	}

	kmsg_dump_rewind(&iter);
	kmsg_dump_get_buffer(&iter, false, gtaxl_buf + GTAXL_HDR,
			     GTAXL_BUFSZ - GTAXL_HDR, &len);
	memset(gtaxl_buf, 0, GTAXL_HDR);
	snprintf(gtaxl_buf, GTAXL_HDR, "GTAXLLOG\nlen=%zu\nT=%llu ms\nrun=%u\n",
		 len, local_clock() / 1000000, ++gtaxl_runs);

	w = kernel_write(f, gtaxl_buf, GTAXL_HDR + len, &pos);
	if (w < 0)
		ret = w;
	else
		ret = vfs_fsync(f, 0);
close:
	fput(f);
unlock:
	mutex_unlock(&gtaxl_lock);
	return ret;
}

static void gtaxl_logdump_work(struct work_struct *w);
static DECLARE_DELAYED_WORK(gtaxl_dwork, gtaxl_logdump_work);

static void gtaxl_logdump_work(struct work_struct *w)
{
	int ret = gtaxl_logdump_once();

	if (ret && ret != -ENODEV && gtaxl_runs == 0)
		pr_warn_once("gtaxl-logdump: write failed %d\n", ret);
	if (gtaxl_runs < GTAXL_MAXRUNS)
		schedule_delayed_work(&gtaxl_dwork, GTAXL_PERIOD);
}

static int gtaxl_logdump_reboot(struct notifier_block *nb, unsigned long ev,
				void *data)
{
	cancel_delayed_work_sync(&gtaxl_dwork);
	pr_info("gtaxl-logdump: final dump on reboot, ret %d\n",
		gtaxl_logdump_once());
	/* a second dump so the line above is included */
	gtaxl_logdump_once();
	return NOTIFY_DONE;
}

static struct notifier_block gtaxl_logdump_nb = {
	.notifier_call = gtaxl_logdump_reboot,
	.priority = INT_MAX,
};

static int __init gtaxl_logdump_init(void)
{
	gtaxl_buf = vzalloc(GTAXL_BUFSZ);
	if (!gtaxl_buf)
		return -ENOMEM;
	register_reboot_notifier(&gtaxl_logdump_nb);
	schedule_delayed_work(&gtaxl_dwork, GTAXL_PERIOD);
	return 0;
}
late_initcall(gtaxl_logdump_init);
