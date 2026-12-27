// SPDX-License-Identifier: GPL-2.0
/*
 * TEMP D35: load the closed Exynos7870 ISP library (fimc_is_lib.bin) and call
 * only its entry functions. No camera hardware is touched.
 *
 * The blob is linked for one address and has no relocation table: the 3.18
 * kernel maps it at VMALLOC_START + 0xf6000000 + 0x04000000 (39-bit VA). On
 * this kernel that address belongs to the linear map, above the end of RAM, so
 * it is mapped only if nothing else is there. Everything is unmapped and freed
 * again after each run.
 *
 * Nothing happens until root writes to the "run" attribute.
 */
#include <crypto/sha1.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include <asm/cacheflush.h>
#include <asm/neon.h>
#include <asm/tlbflush.h>

#define FL_VA		0xffffff80fa000000UL
#define FL_SIZE		0x380000UL
#define FL_PAGES	(FL_SIZE >> PAGE_SHIFT)
#define FL_BIN_NAME	"fimc_is_lib.bin"
#define FL_BIN_SIZE	2916046
/* code windows (read-only + executable); the rest stays read-write, no-exec */
#define FL_VRA_CODE	0x40000UL
#define FL_DDK_OFF	0x80000UL
#define FL_DDK_CODE	0x240000UL
/* entry points */
#define FL_START	(FL_VA + FL_DDK_OFF)
#define FL_SENSOR_REG	(FL_VA + FL_DDK_OFF + 0x28)
#define FL_GET_FUNC	(FL_VA + FL_DDK_OFF + 0x40)

static const u8 fl_sha1[SHA1_DIGEST_SIZE] = {
	0x22, 0x41, 0x92, 0x14, 0xef, 0x64, 0xf9, 0x22, 0xec, 0xdc,
	0x90, 0x7f, 0xe6, 0x95, 0x9a, 0x45, 0x3e, 0x49, 0x27, 0x23,
};

static DEFINE_MUTEX(fl_lock);
static struct page *fl_pages[FL_PAGES];
static struct user_fpsimd_state fl_fpsimd;
static unsigned int fl_prints, fl_asserts, fl_unexpected_calls;
static char fl_result[256] = "not run\n";

/* ---- stub kernel functions handed to the library ---- */

static void fl_print(const char *what, const char *s)
{
	char buf[160];

	fl_prints++;
	if (strncpy_from_kernel_nofault(buf, s, sizeof(buf)) < 0)
		strscpy(buf, "<bad pointer>");
	buf[sizeof(buf) - 1] = '\0';
	/* never used as a format string */
	pr_info("fimc_is_lib: lib bin %s: %s\n", what, strim(buf));
}

/* slot 0: fimc_is_log_write_console(char *str) */
static int fl_log_console(const char *str)
{
	fl_print("console", str);
	return 0;
}

/* slot 29: fimc_is_log_write(const char *fmt, ...), arguments not expanded */
static int fl_log(const char *fmt)
{
	fl_print("log", fmt);
	return 0;
}

/* slot 3: fimc_is_assert(), BUG_ON(1) in 3.18 */
static void fl_assert(void)
{
	fl_asserts++;
	pr_warn("fimc_is_lib: library assert from %pS\n",
		__builtin_return_address(0));
}

static u64 fl_unexpected(unsigned int slot)
{
	fl_unexpected_calls++;
	pr_warn("fimc_is_lib: unexpected call of table slot %u\n", slot);
	return 0;
}

#define FL_TEN(X, t) \
	X(t##0) X(t##1) X(t##2) X(t##3) X(t##4) \
	X(t##5) X(t##6) X(t##7) X(t##8) X(t##9)
#define FL_HUNDRED(X) \
	FL_TEN(X, ) FL_TEN(X, 1) FL_TEN(X, 2) FL_TEN(X, 3) FL_TEN(X, 4) \
	FL_TEN(X, 5) FL_TEN(X, 6) FL_TEN(X, 7) FL_TEN(X, 8) FL_TEN(X, 9)

#define FL_STUB(n) static u64 fl_slot_##n(void) { return fl_unexpected(n); }
FL_HUNDRED(FL_STUB)

#define FL_ENTRY(n) (void *)fl_slot_##n,
static void *fl_table[100];
static void * const fl_table_default[100] = { FL_HUNDRED(FL_ENTRY) };

/* sensor interface handed to the library; only stored in this phase */
static void *fl_sensor_itf[128];

static u64 fl_sensor_stub(void)
{
	fl_unexpected_calls++;
	pr_warn("fimc_is_lib: unexpected sensor callback\n");
	return 0;
}

/* ---- fixed-address mapping ---- */

static int fl_map_pte(pte_t *pte, unsigned long addr, void *data)
{
	struct page *page = fl_pages[(addr - FL_VA) >> PAGE_SHIFT];

	if (!pte_none(ptep_get(pte)))
		return -EEXIST;
	set_pte_at(&init_mm, addr, pte, mk_pte(page, PAGE_KERNEL));
	return 0;
}

static bool fl_pte_is_ours(pte_t *pte, unsigned long addr)
{
	pte_t old = ptep_get(pte);

	return pte_present(old) &&
	       pte_page(old) == fl_pages[(addr - FL_VA) >> PAGE_SHIFT];
}

static int fl_rox_pte(pte_t *pte, unsigned long addr, void *data)
{
	if (!fl_pte_is_ours(pte, addr))
		return -EINVAL;
	set_pte_at(&init_mm, addr, pte,
		   mk_pte(fl_pages[(addr - FL_VA) >> PAGE_SHIFT],
			  PAGE_KERNEL_ROX));
	return 0;
}

static int fl_clear_pte(pte_t *pte, unsigned long addr, void *data)
{
	if (fl_pte_is_ours(pte, addr))
		pte_clear(&init_mm, addr, pte);
	return 0;
}

static void fl_unmap(void)
{
	unsigned int i;

	apply_to_existing_page_range(&init_mm, FL_VA, FL_SIZE,
				     fl_clear_pte, NULL);
	flush_tlb_kernel_range(FL_VA, FL_VA + FL_SIZE);

	for (i = 0; i < FL_PAGES; i++) {
		if (fl_pages[i])
			__free_page(fl_pages[i]);
		fl_pages[i] = NULL;
	}
}

static int fl_check_va(void)
{
	phys_addr_t phys = FL_VA - PAGE_OFFSET + PHYS_OFFSET;

	BUILD_BUG_ON(FL_VA < PAGE_OFFSET || FL_VA + FL_SIZE > PAGE_END);

	pr_info("fimc_is_lib: lib bin VA %lx is linear-map phys %pa\n",
		FL_VA, &phys);
	if (region_intersects(phys, FL_SIZE, IORESOURCE_SYSTEM_RAM,
			      IORES_DESC_NONE) != REGION_DISJOINT ||
	    pfn_valid(PHYS_PFN(phys)) ||
	    pfn_valid(PHYS_PFN(phys + FL_SIZE - 1))) {
		pr_err("fimc_is_lib: that range is System RAM, not mapping\n");
		return -EBUSY;
	}
	return 0;
}

static int fl_map(void)
{
	unsigned int i;
	int ret;

	ret = fl_check_va();
	if (ret)
		return ret;

	for (i = 0; i < FL_PAGES; i++) {
		fl_pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO);
		if (!fl_pages[i]) {
			ret = -ENOMEM;
			goto err;
		}
	}

	ret = apply_to_page_range(&init_mm, FL_VA, FL_SIZE, fl_map_pte, NULL);
	if (ret)
		goto err;
	flush_tlb_kernel_range(FL_VA, FL_VA + FL_SIZE);
	return 0;
err:
	fl_unmap();
	return ret;
}

static int fl_protect_code(unsigned long off, unsigned long size)
{
	unsigned long start = FL_VA + off;
	int ret;

	ret = apply_to_existing_page_range(&init_mm, start, size,
					   fl_rox_pte, NULL);
	flush_tlb_kernel_range(start, start + size);
	if (!ret)
		flush_icache_range(start, start + size);
	return ret;
}

/* ---- the run ---- */

typedef void (*fl_start_t)(void **table);
typedef int (*fl_get_func_t)(u32 type, void **out);
typedef int (*fl_sensor_reg_t)(void *itf);

static bool fl_in_image(const void *p)
{
	return (unsigned long)p >= FL_VA &&
	       (unsigned long)p <= FL_VA + FL_SIZE - sizeof(void *);
}

static int fl_call_entries(void)
{
	static const char * const names[] = { "3AA", "ISP", "TPU" };
	unsigned int i;
	int ret, bad = 0;

	memcpy(fl_table, fl_table_default, sizeof(fl_table));
	fl_table[0] = (void *)fl_log_console;
	fl_table[3] = (void *)fl_assert;
	fl_table[29] = (void *)fl_log;
	for (i = 0; i < ARRAY_SIZE(fl_sensor_itf); i++)
		fl_sensor_itf[i] = (void *)fl_sensor_stub;

	pr_info("fimc_is_lib: lib bin calling start at %lx\n", FL_START);
	kernel_neon_begin(&fl_fpsimd);
	((fl_start_t)FL_START)(fl_table);
	kernel_neon_end(&fl_fpsimd);
	pr_info("fimc_is_lib: lib bin start returned\n");

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		void **funcs = NULL;
		void *first = NULL;

		kernel_neon_begin(&fl_fpsimd);
		ret = ((fl_get_func_t)FL_GET_FUNC)(i + 1, (void **)&funcs);
		kernel_neon_end(&fl_fpsimd);

		if (fl_in_image(funcs))
			first = funcs[0];
		pr_info("fimc_is_lib: lib bin get_lib_func(%s) ret %d table %px first %px\n",
			names[i], ret, funcs, first);
		if (ret || !fl_in_image(first))
			bad++;
	}

	kernel_neon_begin(&fl_fpsimd);
	ret = ((fl_sensor_reg_t)FL_SENSOR_REG)(fl_sensor_itf);
	kernel_neon_end(&fl_fpsimd);
	pr_info("fimc_is_lib: lib bin sensor register ret %d\n", ret);
	if (ret)
		bad++;

	return bad ? -EIO : 0;
}

static int fl_run(struct device *dev)
{
	const struct firmware *fw;
	u8 digest[SHA1_DIGEST_SIZE];
	int ret;

	fl_prints = 0;
	fl_asserts = 0;
	fl_unexpected_calls = 0;

	ret = request_firmware_direct(&fw, FL_BIN_NAME, dev);
	if (ret) {
		dev_err(dev, "fimc_is_lib: cannot load %s: %d\n",
			FL_BIN_NAME, ret);
		return ret;
	}
	if (fw->size != FL_BIN_SIZE) {
		dev_err(dev, "fimc_is_lib: size %zu, expected %d\n",
			fw->size, FL_BIN_SIZE);
		ret = -EINVAL;
		goto out_fw;
	}
	sha1(fw->data, fw->size, digest);
	if (memcmp(digest, fl_sha1, sizeof(digest))) {
		dev_err(dev, "fimc_is_lib: unknown sha1 %*phN\n",
			SHA1_DIGEST_SIZE, digest);
		ret = -EINVAL;
		goto out_fw;
	}

	ret = fl_map();
	if (ret)
		goto out_fw;

	/* The file starts at the base address; 0x80000 is only the entry. */
	memcpy((void *)FL_VA, fw->data, fw->size);
	ret = fl_protect_code(0, FL_VRA_CODE);
	if (!ret)
		ret = fl_protect_code(FL_DDK_OFF, FL_DDK_CODE);
	if (!ret)
		ret = fl_call_entries();
	if (!ret && (fl_asserts || fl_unexpected_calls))
		ret = -EIO;

	fl_unmap();
out_fw:
	release_firmware(fw);
	return ret;
}

static ssize_t run_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	int ret;

	mutex_lock(&fl_lock);
	ret = fl_run(dev);
	scnprintf(fl_result, sizeof(fl_result),
		  "%s ret=%d prints=%u asserts=%u unexpected=%u\n",
		  ret ? "FAIL" : "PASS", ret, fl_prints, fl_asserts,
		  fl_unexpected_calls);
	pr_info("fimc_is_lib: lib bin result %s", fl_result);
	mutex_unlock(&fl_lock);

	return ret ? ret : count;
}
static DEVICE_ATTR_WO(run);

static ssize_t result_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	return sysfs_emit(buf, "%s", fl_result);
}
static DEVICE_ATTR_RO(result);

static struct attribute *fl_attrs[] = {
	&dev_attr_run.attr,
	&dev_attr_result.attr,
	NULL,
};
ATTRIBUTE_GROUPS(fl);

static struct platform_device *fl_pdev;

static int __init fl_init(void)
{
	struct platform_device_info info = {
		.name = "gtaxl-fimc-lib",
		.id = PLATFORM_DEVID_NONE,
	};
	int ret;

	fl_pdev = platform_device_register_full(&info);
	if (IS_ERR(fl_pdev))
		return PTR_ERR(fl_pdev);

	ret = device_add_groups(&fl_pdev->dev, fl_groups);
	if (ret)
		platform_device_unregister(fl_pdev);
	return ret;
}

static void __exit fl_exit(void)
{
	device_remove_groups(&fl_pdev->dev, fl_groups);
	platform_device_unregister(fl_pdev);
}
module_init(fl_init);
module_exit(fl_exit);

MODULE_DESCRIPTION("TEMP: Exynos7870 ISP library load probe");
MODULE_LICENSE("GPL");
MODULE_FIRMWARE(FL_BIN_NAME);
