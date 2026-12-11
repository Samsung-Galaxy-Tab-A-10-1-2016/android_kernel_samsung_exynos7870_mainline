/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Semtech SX9306 capacitive grip sensor register definitions.
 *
 * Register map, bit definitions and initial values are taken from the
 * Samsung exynos7870 3.18 vendor driver (drivers/sensors/sx9306_reg.h).
 */

#ifndef _SX9306_H
#define _SX9306_H

#include <linux/bits.h>
#include <linux/types.h>

/* I2C registers */
#define SX9306_IRQSTAT_REG		0x00
#define SX9306_TCHCMPSTAT_REG		0x01
#define SX9306_IRQ_ENABLE_REG		0x03
#define SX9306_CPS_CTRL0_REG		0x06
#define SX9306_CPS_CTRL1_REG		0x07
#define SX9306_CPS_CTRL2_REG		0x08
#define SX9306_CPS_CTRL3_REG		0x09
#define SX9306_CPS_CTRL4_REG		0x0A
#define SX9306_CPS_CTRL5_REG		0x0B
#define SX9306_CPS_CTRL6_REG		0x0C
#define SX9306_CPS_CTRL7_REG		0x0D
#define SX9306_CPS_CTRL8_REG		0x0E
#define SX9306_SAR_CTRL0_REG		0x0F
#define SX9306_SAR_CTRL1_REG		0x10
#define SX9306_SOFTRESET_REG		0x7F

/* Sensor readback registers */
#define SX9306_REGSENSORSELECT		0x20
#define SX9306_REGUSEMSB		0x21
#define SX9306_REGUSELSB		0x22
#define SX9306_REGAVGMSB		0x23
#define SX9306_REGAVGLSB		0x24
#define SX9306_REGDIFFMSB		0x25
#define SX9306_REGDIFFLSB		0x26
#define SX9306_REGOFFSETMSB		0x27
#define SX9306_REGOFFSETLSB		0x28

/* IRQSTAT register (reading the register clears the latched flags) */
#define SX9306_IRQSTAT_RESET_FLAG	BIT(7)
#define SX9306_IRQSTAT_TOUCH_FLAG	BIT(6)
#define SX9306_IRQSTAT_RELEASE_FLAG	BIT(5)
#define SX9306_IRQSTAT_COMPDONE_FLAG	BIT(4)
#define SX9306_IRQSTAT_CONV_FLAG	BIT(3)
#define SX9306_IRQSTAT_TXENSTAT_FLAG	BIT(0)

#define SX9306_IRQ_PROCESS_MASK		(SX9306_IRQSTAT_TOUCH_FLAG | \
					 SX9306_IRQSTAT_RELEASE_FLAG)

/* TCHCMPSTAT: one touch bit per sensor channel */
#define SX9306_TCHCMPSTAT_TCHSTAT0_FLAG	BIT(4)
#define SX9306_TCHCMPSTAT_TCHSTAT1_FLAG	BIT(5)
#define SX9306_TCHCMPSTAT_TCHSTAT2_FLAG	BIT(6)
#define SX9306_TCHCMPSTAT_TCHSTAT3_FLAG	BIT(7)

#define SX9306_SOFTRESET		0xDE
#define SX9306_DEFAULT_NORMAL_TH	17

/* Indexes into the runtime register table (order kept from the old driver) */
enum sx9306_reg_index {
	SX9306_REG_IRQ_ENABLE = 0,
	SX9306_REG_CTRL0,
	SX9306_REG_CTRL1,
	SX9306_REG_CTRL2,
	SX9306_REG_CTRL3,
	SX9306_REG_CTRL4,
	SX9306_REG_CTRL5,
	SX9306_REG_CTRL6,
	SX9306_REG_CTRL7,
	SX9306_REG_CTRL8,
	SX9306_REG_SAR_CTRL0,
	SX9306_REG_SAR_CTRL1,
	SX9306_NUM_REGS,
};

struct sx9306_reg_data {
	u8 reg;
	u8 val;
};

struct i2c_client;
struct input_dev;

struct sx9306_data {
	struct i2c_client *client;
	struct input_dev *input;
	unsigned int irq;
	u8 normal_th;
	u8 ta_th;
	u8 channel_main;
	u8 channel_sub1;
	u8 enable_csx;
	bool touched;
	struct sx9306_reg_data regs[SX9306_NUM_REGS];
};

#endif /* _SX9306_H */
