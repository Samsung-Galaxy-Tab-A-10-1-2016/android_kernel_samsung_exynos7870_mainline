/* SPDX-License-Identifier: GPL-2.0 */
/*
 * STMicroelectronics FingerTipS FTS1BA90A Dualization touchscreen driver
 * (Set B: revision 07 only)
 *
 * Register map and command definitions referenced from Samsung Exynos7870
 * 3.18.140 kernel (drivers/input/touchscreen/stm_fts1ba90a_d/).
 */

#ifndef _STM_FTS1BA90A_D_H_
#define _STM_FTS1BA90A_D_H_

#include <linux/types.h>

#define D_FTS_TS_DRV_NAME			"d_fts_touch"

#define D_FTS_ID0				0x39
#define D_FTS_ID1				0x36

#define D_FTS_FIFO_MAX				32
#define D_FTS_EVENT_SIZE			8
#define D_FTS_MAX_FINGERS			10

#define D_FTS_CMD_SENSE_ON			0x10
#define D_FTS_CMD_SENSE_OFF			0x11
#define D_FTS_CMD_SW_RESET			0x12
#define D_FTS_CMD_FORCE_CALIBRATION		0x13

#define D_FTS_READ_DEVICE_ID			0x22
#define D_FTS_READ_PANEL_INFO			0x23
#define D_FTS_READ_FW_VERSION			0x24

#define D_FTS_READ_ONE_EVENT			0x60
#define D_FTS_READ_ALL_EVENT			0x61
#define D_FTS_CMD_CLEAR_ALL_EVENT		0x62

#define D_FTS_COORDINATE_EVENT			0
#define D_FTS_STATUS_EVENT			1
#define D_FTS_GESTURE_EVENT			2
#define D_FTS_VENDOR_EVENT			3

#define D_FTS_COORDINATE_ACTION_NONE		0
#define D_FTS_COORDINATE_ACTION_PRESS		1
#define D_FTS_COORDINATE_ACTION_MOVE		2
#define D_FTS_COORDINATE_ACTION_RELEASE		3

#define D_FTS_EVENT_ERROR_REPORT		0xF3

struct d_fts_event_coordinate {
	u8 eid:2;
	u8 tid:4;
	u8 tchsta:2;
	u8 x_11_4;
	u8 y_11_4;
	u8 y_3_0:4;
	u8 x_3_0:4;
	u8 major;
	u8 minor;
	u8 z:6;
	u8 ttype_3_2:2;
	u8 left_event:6;
	u8 ttype_1_0:2;
} __packed;

#endif /* _STM_FTS1BA90A_D_H_ */
