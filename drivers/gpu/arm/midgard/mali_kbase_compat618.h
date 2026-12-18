/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Compatibility shims to build Mali Midgard r28p0 against Linux 6.18.
 * Force-included for every file of the driver via Kbuild (-include).
 */
#ifndef _MALI_KBASE_COMPAT618_H_
#define _MALI_KBASE_COMPAT618_H_

#include <linux/version.h>
#include <linux/hrtimer.h>
#include <linux/timer.h>
#include <linux/string.h>
#include <linux/fdtable.h>
#include <linux/of.h>
#include <linux/mm.h>

/* hrtimer_init() was removed; callers set ->function right after init. */
static inline enum hrtimer_restart kbase_compat_hrtimer_dummy(struct hrtimer *t)
{
	return HRTIMER_NORESTART;
}
#define hrtimer_init(t, c, m) \
	hrtimer_setup((t), kbase_compat_hrtimer_dummy, (c), (m))
#define hrtimer_init_on_stack(t, c, m) \
	hrtimer_setup_on_stack((t), kbase_compat_hrtimer_dummy, (c), (m))

#define del_timer(t)      timer_delete(t)
#define del_timer_sync(t) timer_delete_sync(t)
#define strlcpy(d, s, n)  strscpy((d), (s), (n))
#define ksys_close(fd)    close_fd(fd)

#endif
