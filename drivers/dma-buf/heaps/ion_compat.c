// SPDX-License-Identifier: GPL-2.0
/*
 * /dev/ion (modern, 4.12+ ABI) on top of DMA-BUF heaps, for 32-bit vendor
 * blobs that use libion.
 *
 * libion probes the ABI with ION_IOC_FREE and selects the modern interface
 * when that returns -ENOTTY. In that interface an allocation is a single
 * ioctl that returns a dma-buf fd; lifetime and mmap are those of the
 * dma-buf, so the driver keeps no per-client state.
 */
#include <linux/bits.h>
#include <linux/dma-heap.h>
#include <linux/fcntl.h>
#include <linux/fdtable.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/uaccess.h>

struct ion_new_allocation_data {
	__u64 len;
	__u32 heap_id_mask;
	__u32 flags;
	__u32 fd;
	__u32 unused;
};

#define ION_IOC_NEW_ALLOC	_IOWR('I', 0, struct ion_new_allocation_data)

/* stock exynos heap id 0 is the system heap */
#define ION_COMPAT_SYSTEM_MASK		BIT(0)

#define ION_FLAG_CACHED			1
#define ION_FLAG_CACHED_NEEDS_SYNC	2
#define ION_FLAG_NOZEROED		8	/* buffers are zeroed anyway */
#define ION_FLAG_SYNC_FORCE		32
#define ION_COMPAT_FLAGS	(ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC | \
				 ION_FLAG_NOZEROED | ION_FLAG_SYNC_FORCE)

static long ion_compat_alloc(void __user *uarg)
{
	struct ion_new_allocation_data data;
	struct dma_heap *heap;
	int fd;

	if (copy_from_user(&data, uarg, sizeof(data)))
		return -EFAULT;

	if (!data.len || data.unused || (data.flags & ~ION_COMPAT_FLAGS))
		return -EINVAL;

	if (!(data.heap_id_mask & ION_COMPAT_SYSTEM_MASK)) {
		pr_warn_ratelimited("ion: unsupported heap mask %#x\n",
				    data.heap_id_mask);
		return -ENODEV;
	}

	heap = dma_heap_find(data.flags & ION_FLAG_CACHED ?
			     "system" : "system-uncached");
	if (!heap)
		return -ENODEV;

	fd = dma_heap_bufferfd_alloc(heap, data.len, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	if (fd < 0)
		return fd;

	data.fd = fd;
	if (copy_to_user(uarg, &data, sizeof(data))) {
		close_fd(fd);
		return -EFAULT;
	}

	return 0;
}

static long ion_compat_ioctl(struct file *file, unsigned int cmd,
			     unsigned long arg)
{
	switch (cmd) {
	case ION_IOC_NEW_ALLOC:
		return ion_compat_alloc((void __user *)arg);
	default:
		/* includes the legacy ION_IOC_FREE probe */
		return -ENOTTY;
	}
}

static const struct file_operations ion_compat_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= ion_compat_ioctl,
	.compat_ioctl	= compat_ptr_ioctl,
};

static struct miscdevice ion_compat_dev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "ion",
	.fops	= &ion_compat_fops,
};
builtin_misc_device(ion_compat_dev);
