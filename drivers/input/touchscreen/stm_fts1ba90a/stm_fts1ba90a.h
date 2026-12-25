/* SPDX-License-Identifier: GPL-2.0 */
/*
 * STMicroelectronics FingerTipS touchscreen driver (gtaxl / Exynos7870)
 *
 * Register map and command definitions referenced from Samsung Exynos7870
 * 3.18.140 kernel (drivers/input/touchscreen/stm/fts_ts.c).
 */

#ifndef _STM_FTS1BA90A_H_
#define _STM_FTS1BA90A_H_

#include <linux/types.h>

#define FTS_TS_DRV_NAME				"fts_touch"

/* FTS1A096 (stock STM_VER5) */
#define FTS_ID0					0x39
#define FTS_ID1					0x80
#define FTS_ID1_REV2				0x6C

#define FTS_FIFO_MAX				32
#define FTS_EVENT_SIZE				8
#define FTS_MAX_FINGERS				10

#define FTS_CMD_SENSE_OFF			0x92
#define FTS_CMD_SENSE_ON			0x93
#define FTS_CMD_KEY_SENSE_ON			0x9B
#define FTS_CMD_CLEAR_ALL_EVENT			0xA1
#define FTS_CMD_FORCE_CALIBRATION		0xA2
#define FTS_CMD_RELEASE_INFO			0xAA

#define FTS_READ_STATUS				0x84
#define FTS_READ_ONE_EVENT			0x85
#define FTS_READ_ALL_EVENT			0x86

#define FTS_EVENTID_NO_EVENT			0x00
#define FTS_EVENTID_ENTER_POINTER		0x03
#define FTS_EVENTID_LEAVE_POINTER		0x04
#define FTS_EVENTID_MOTION_POINTER		0x05
#define FTS_EVENTID_MSKEY			0x0E
#define FTS_EVENTID_ERROR			0x0F
#define FTS_EVENTID_CONTROLLER_READY		0x10
#define FTS_EVENTID_INTERNAL_RELEASE_INFO	0x19
#define FTS_EVENTID_EXTERNAL_RELEASE_INFO	0x1A
#define FTS_EVENTID_ERROR_FLASH_CORRUPTION	0x03

/* EVENTID_MSKEY, byte 2 (stock include/linux/i2c/fts.h) */
#define FTS_TOUCH_KEY_BACK			0x01
#define FTS_TOUCH_KEY_RECENT			0x02
/* stock KEY_RECENT; mainline has no name for code 254 */
#define FTS_KEYCODE_RECENT			254

#endif /* _STM_FTS1BA90A_H_ */
