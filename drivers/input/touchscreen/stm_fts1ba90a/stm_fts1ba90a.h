/* SPDX-License-Identifier: GPL-2.0 */
/*
 * STMicroelectronics FingerTipS FTS1BA90A touchscreen driver (Set A: base)
 *
 * Register map and command definitions referenced from Samsung Exynos7870
 * 3.18.140 kernel (drivers/input/touchscreen/stm_fts1ba90a/).
 */

#ifndef _STM_FTS1BA90A_H_
#define _STM_FTS1BA90A_H_

#include <linux/types.h>

#define FTS_TS_DRV_NAME				"fts_touch"

#define FTS_ID0					0x39
#define FTS_ID1					0x36

#define FTS_FIFO_MAX				32
#define FTS_EVENT_SIZE				8
#define FTS_MAX_FINGERS				10

#define FTS_CMD_SENSE_ON			0x10
#define FTS_CMD_SENSE_OFF			0x11
#define FTS_CMD_SW_RESET			0x12
#define FTS_CMD_FORCE_CALIBRATION		0x13

#define FTS_READ_DEVICE_ID			0x22
#define FTS_READ_PANEL_INFO			0x23
#define FTS_READ_FW_VERSION			0x24

#define FTS_READ_ONE_EVENT			0x60
#define FTS_READ_ALL_EVENT			0x61
#define FTS_CMD_CLEAR_ALL_EVENT			0x62

#define FTS_COORDINATE_EVENT			0
#define FTS_STATUS_EVENT			1
#define FTS_GESTURE_EVENT			2
#define FTS_VENDOR_EVENT			3

#define FTS_COORDINATE_ACTION_NONE		0
#define FTS_COORDINATE_ACTION_PRESS		1
#define FTS_COORDINATE_ACTION_MOVE		2
#define FTS_COORDINATE_ACTION_RELEASE		3

#define FTS_EVENT_STATUS_REPORT			0x43
#define FTS_EVENT_ERROR_REPORT			0xF3

struct fts_event_coordinate {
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

#endif /* _STM_FTS1BA90A_H_ */
