/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Silicon Mitus SM5703 MFD definitions
 *
 * Register addresses referenced from Samsung Exynos7870 3.18.140 kernel.
 */

#ifndef __LINUX_MFD_SM5703_H
#define __LINUX_MFD_SM5703_H

#include <linux/bits.h>
#include <linux/regmap.h>

/* SM5703 Charger / MFD Registers */
#define SM5703_REG_INT1			0x00
#define SM5703_REG_INT2			0x01
#define SM5703_REG_INT3			0x02
#define SM5703_REG_INT4			0x03
#define SM5703_REG_INTMSK1		0x04
#define SM5703_REG_INTMSK2		0x05
#define SM5703_REG_INTMSK3		0x06
#define SM5703_REG_INTMSK4		0x07
#define SM5703_REG_STATUS1		0x08
#define SM5703_REG_STATUS2		0x09
#define SM5703_REG_STATUS3		0x0A
#define SM5703_REG_STATUS4		0x0B
#define SM5703_REG_STATUS5		0x6B

#define SM5703_STATUS3_CHGON		BIT(0)
#define SM5703_STATUS3_TOPOFF		BIT(2)
#define SM5703_STATUS3_DONE		BIT(3)
#define SM5703_STATUS5_VBUSOK		BIT(5)
#define SM5703_STATUS5_VBUSUVLO		BIT(6)
#define SM5703_STATUS5_VBUSOVP		BIT(7)

#define SM5703_REG_CNTL			0x0C
#define SM5703_REG_VBUSCNTL		0x0D
#define SM5703_REG_CHGCNTL2		0x0F
#define SM5703_REG_CHGCNTL3		0x10
#define SM5703_VBUSLIMIT_MASK		0x3F
#define SM5703_REG_CHGCNTL1		0x0E
#define SM5703_REG_CHGCNTL2		0x0F
#define SM5703_REG_CHGCNTL3		0x10
#define SM5703_REG_CHGCNTL4		0x11
#define SM5703_REG_CHGCNTL5		0x12
#define SM5703_REG_CHGCNTL6		0x13
#define SM5703_REG_LDOOUT1CNTL		0x1A
#define SM5703_REG_LDOOUT2CNTL		0x1B
#define SM5703_REG_LDOOUT3CNTL		0x1C
#define SM5703_REG_BUCKCNTL		0x1D
#define SM5703_REG_DEVICE_ID		0x1E

#define SM5703_OP_MODE_MASK		0x07
#define SM5703_OP_MODE_SUSPEND		0x00
#define SM5703_OP_MODE_CHG_OFF		0x04
#define SM5703_OP_MODE_CHG_ON		0x05
#define SM5703_OP_MODE_FLASH_BOOST	0x06
#define SM5703_OP_MODE_USB_OTG		0x07

struct sm5703_dev {
	struct device *dev;
	struct i2c_client *i2c;
	struct regmap *regmap;
	int irq;
};

#endif /* __LINUX_MFD_SM5703_H */
