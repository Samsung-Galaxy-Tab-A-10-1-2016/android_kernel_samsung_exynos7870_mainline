/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __LINUX_SOC_SAMSUNG_GTAXL_CAMERA_H
#define __LINUX_SOC_SAMSUNG_GTAXL_CAMERA_H

struct class;

/* The "camera" class of the stock HAL ABI, NULL until it is registered */
struct class *gtaxl_camera_class(void);

#endif
