// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019, Huaqin Telecom Technology Co., Ltd
 *
 * Author: Jerry Han <jerry.han.hq@gmail.com>
 *
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/string.h>

#include <linux/gpio/consumer.h>
#include <linux/regulator/consumer.h>

#include <drm/drm_device.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

/* gtaxl (ROM 3.18 hx8279d_lcd_ctrl.c): backlight is driven by DCS commands to
 * the panel DDI itself - page 4 (0xB0 0x04), register 0xB8 = brightness_table
 * [ui_level]. FLED on SM5703 is the camera flash, not the LCD backlight.
 * The levels run to 306 as in the vendor driver, where 306 gives DDI 255.
 */
#define GTAXL_BL_UI_MAX		306
#define GTAXL_BL_UI_DEFAULT	117
#define GTAXL_BL_DDI_PAGE4	{ 0xB0, 0x04 }

static const u8 gtaxl_brightness_table[GTAXL_BL_UI_MAX + 1] = {
	  0,   1,   1,   2,   3,   3,   4,   5,   6,   7,   7,   8,   9,  10,  10,  11,
	 12,  13,  14,  14,  15,  16,  17,  17,  18,  19,  20,  21,  21,  22,  23,  24,
	 24,  25,  26,  27,  28,  28,  29,  30,  31,  31,  32,  33,  34,  35,  35,  36,
	 37,  38,  39,  39,  40,  41,  42,  42,  43,  44,  45,  46,  46,  47,  48,  49,
	 49,  50,  51,  52,  53,  53,  54,  55,  56,  56,  57,  58,  59,  60,  60,  61,
	 62,  63,  63,  64,  65,  66,  67,  67,  68,  69,  70,  71,  71,  72,  73,  74,
	 74,  75,  76,  77,  78,  78,  79,  80,  81,  81,  82,  83,  84,  85,  85,  86,
	 87,  88,  88,  89,  90,  91,  92,  92,  93,  94,  95,  95,  96,  97,  98,  99,
	 99, 100, 101, 102, 103, 103, 104, 105, 106, 106, 107, 108, 109, 110, 110, 111,
	112, 113, 113, 114, 115, 116, 117, 117, 118, 119, 120, 120, 121, 122, 123, 124,
	124, 125, 126, 127, 127, 128, 129, 130, 131, 131, 132, 133, 134, 135, 135, 136,
	137, 138, 138, 139, 140, 141, 142, 142, 143, 144, 145, 145, 146, 147, 148, 149,
	149, 150, 151, 152, 152, 153, 154, 155, 156, 156, 157, 158, 159, 159, 160, 161,
	162, 163, 163, 164, 165, 166, 167, 167, 168, 169, 170, 170, 171, 172, 173, 174,
	174, 175, 176, 177, 177, 178, 179, 180, 181, 181, 182, 183, 184, 184, 185, 186,
	187, 188, 188, 189, 190, 191, 191, 192, 193, 194, 195, 195, 196, 197, 198, 199,
	199, 200, 201, 202, 202, 203, 204, 205, 206, 206, 207, 208, 209, 209, 210, 211,
	212, 213, 213, 214, 215, 216, 216, 217, 218, 219, 220, 220, 221, 222, 223, 223,
	224, 225, 226, 227, 227, 228, 229, 230, 230, 231, 232, 233, 234, 234, 235, 236,
	237, 238, 255,
};

struct panel_cmd {
	char cmd;
	char data;
};

/*
 * gtaxl BOE glass (lcdtype & 0xff == 0): the writes of ROM 3.18 hx8279d_init()
 * in its order (preamble, SEQ_CMD_TABLE, SEQ_CMD_TABLE_BL, page 0), generated
 * from hx8279d_param.h.
 */
static const struct panel_cmd gtaxl_boe_on_cmds[] = {
	{ 0xB0, 0x05 }, { 0xB1, 0xE5 }, { 0xB3, 0x32 }, { 0xB0, 0x00 },
	{ 0xB3, 0x88 }, { 0xB0, 0x04 }, { 0xB8, 0x00 }, { 0xB0, 0x00 },
	{ 0xB0, 0x00 }, { 0xB6, 0x03 }, { 0xBA, 0x8B }, { 0xBF, 0x15 },
	{ 0xC0, 0x0F }, { 0xC2, 0x0C }, { 0xC3, 0x02 }, { 0xC4, 0x0C },
	{ 0xC5, 0x02 }, { 0xB0, 0x01 }, { 0xE0, 0x0F }, { 0xE1, 0x0F },
	{ 0xDC, 0x10 }, { 0xDD, 0x10 }, { 0xCC, 0x0F }, { 0xCD, 0x0F },
	{ 0xC8, 0x10 }, { 0xC9, 0x10 }, { 0xB0, 0x03 }, { 0xC5, 0x2C },
	{ 0xDE, 0x2C }, { 0xCA, 0x42 }, { 0xD6, 0x88 }, { 0xD7, 0x08 },
	{ 0xD2, 0x06 }, { 0xD3, 0x06 }, { 0xB0, 0x05 }, { 0xB3, 0x52 },
	{ 0xB0, 0x06 }, { 0xB8, 0xA5 }, { 0xC0, 0xA5 }, { 0xC7, 0x0F },
	{ 0xD5, 0x32 }, { 0xB0, 0x02 }, { 0xC0, 0x00 }, { 0xC1, 0x14 },
	{ 0xC2, 0x16 }, { 0xC3, 0x24 }, { 0xC4, 0x25 }, { 0xC5, 0x31 },
	{ 0xC6, 0x2A }, { 0xC7, 0x2D }, { 0xC8, 0x33 }, { 0xC9, 0x37 },
	{ 0xCA, 0x3F }, { 0xCB, 0x3F }, { 0xCC, 0x3F }, { 0xCD, 0x2D },
	{ 0xCE, 0x2E }, { 0xCF, 0x29 }, { 0xD0, 0x04 }, { 0xD2, 0x00 },
	{ 0xD3, 0x14 }, { 0xD4, 0x14 }, { 0xD5, 0x26 }, { 0xD6, 0x2D },
	{ 0xD7, 0x31 }, { 0xD8, 0x38 }, { 0xD9, 0x3D }, { 0xDA, 0x3F },
	{ 0xDB, 0x3F }, { 0xDC, 0x3F }, { 0xDD, 0x3F }, { 0xDE, 0x3F },
	{ 0xDF, 0x38 }, { 0xE0, 0x35 }, { 0xE1, 0x2D }, { 0xE2, 0x0A },
	{ 0xB0, 0x06 }, { 0xB8, 0xA5 }, { 0xBC, 0x33 }, { 0xB0, 0x07 },
	{ 0xB2, 0x04 }, { 0xB3, 0x0C }, { 0xB4, 0x1C }, { 0xB5, 0x2C },
	{ 0xB6, 0x3C }, { 0xB7, 0x5C }, { 0xB8, 0x7C }, { 0xB9, 0xBC },
	{ 0xBA, 0xF5 }, { 0xBB, 0x74 }, { 0xBC, 0xEF }, { 0xBD, 0xF1 },
	{ 0xBE, 0x6B }, { 0xBF, 0xE3 }, { 0xCB, 0x05 }, { 0xCC, 0x6B },
	{ 0xC0, 0x20 }, { 0xC1, 0x6A }, { 0xC2, 0x8A }, { 0xC3, 0xA6 },
	{ 0xC4, 0xB5 }, { 0xC5, 0xC6 }, { 0xC6, 0xDA }, { 0xC7, 0xE4 },
	{ 0xC8, 0xE8 }, { 0xB0, 0x08 }, { 0xB2, 0x04 }, { 0xB3, 0x0C },
	{ 0xB4, 0x1C }, { 0xB5, 0x2C }, { 0xB6, 0x3C }, { 0xB7, 0x5C },
	{ 0xB8, 0x7C }, { 0xB9, 0xBC }, { 0xBA, 0xFF }, { 0xBB, 0x81 },
	{ 0xBC, 0x01 }, { 0xBD, 0x03 }, { 0xBE, 0x82 }, { 0xBF, 0x02 },
	{ 0xCB, 0x06 }, { 0xCC, 0xAF }, { 0xC0, 0x41 }, { 0xC1, 0x87 },
	{ 0xC2, 0xA5 }, { 0xC3, 0xC2 }, { 0xC4, 0xD2 }, { 0xC5, 0xE4 },
	{ 0xC6, 0xF7 }, { 0xC7, 0xFC }, { 0xC8, 0xFC }, { 0xB0, 0x09 },
	{ 0xB2, 0x04 }, { 0xB3, 0x0C }, { 0xB4, 0x1C }, { 0xB5, 0x2C },
	{ 0xB6, 0x3C }, { 0xB7, 0x5C }, { 0xB8, 0x7C }, { 0xB9, 0xB7 },
	{ 0xBA, 0xFD }, { 0xBB, 0x83 }, { 0xBC, 0x05 }, { 0xBD, 0x07 },
	{ 0xBE, 0x86 }, { 0xBF, 0xFE }, { 0xCB, 0x06 }, { 0xCC, 0xAB },
	{ 0xC0, 0x40 }, { 0xC1, 0x87 }, { 0xC2, 0xA2 }, { 0xC3, 0xBC },
	{ 0xC4, 0xCC }, { 0xC5, 0xDD }, { 0xC6, 0xF2 }, { 0xC7, 0xF8 },
	{ 0xC8, 0xFA }, { 0xB0, 0x0A }, { 0xB2, 0x04 }, { 0xB3, 0x0C },
	{ 0xB4, 0x1C }, { 0xB5, 0x2C }, { 0xB6, 0x3C }, { 0xB7, 0x5C },
	{ 0xB8, 0x7C }, { 0xB9, 0xBC }, { 0xBA, 0xF5 }, { 0xBB, 0x74 },
	{ 0xBC, 0xEF }, { 0xBD, 0xF1 }, { 0xBE, 0x6B }, { 0xBF, 0xE3 },
	{ 0xCB, 0x05 }, { 0xCC, 0x6B }, { 0xC0, 0x20 }, { 0xC1, 0x6A },
	{ 0xC2, 0x8A }, { 0xC3, 0xA6 }, { 0xC4, 0xB5 }, { 0xC5, 0xC6 },
	{ 0xC6, 0xCA }, { 0xC7, 0xE4 }, { 0xC8, 0xE8 }, { 0xB0, 0x0B },
	{ 0xB2, 0x04 }, { 0xB3, 0x0C }, { 0xB4, 0x1C }, { 0xB5, 0x2C },
	{ 0xB6, 0x3C }, { 0xB7, 0x5C }, { 0xB8, 0x7C }, { 0xB9, 0xBC },
	{ 0xBA, 0xFF }, { 0xBB, 0x81 }, { 0xBC, 0x01 }, { 0xBD, 0x03 },
	{ 0xBE, 0x82 }, { 0xBF, 0xFE }, { 0xCB, 0x06 }, { 0xCC, 0xAB },
	{ 0xC0, 0x41 }, { 0xC1, 0x87 }, { 0xC2, 0xA5 }, { 0xC3, 0xC2 },
	{ 0xC4, 0xD2 }, { 0xC5, 0xE4 }, { 0xC6, 0xF7 }, { 0xC7, 0xFC },
	{ 0xC8, 0xFC }, { 0xB0, 0x0C }, { 0xB2, 0x04 }, { 0xB3, 0x0C },
	{ 0xB4, 0x1C }, { 0xB5, 0x2C }, { 0xB6, 0x3C }, { 0xB7, 0x5C },
	{ 0xB8, 0x7C }, { 0xB9, 0xB7 }, { 0xBA, 0xFD }, { 0xBB, 0x83 },
	{ 0xBC, 0x05 }, { 0xBD, 0x07 }, { 0xBE, 0x86 }, { 0xBF, 0x00 },
	{ 0xCB, 0x06 }, { 0xCC, 0xAF }, { 0xC0, 0x40 }, { 0xC1, 0x87 },
	{ 0xC2, 0xA2 }, { 0xC3, 0xBC }, { 0xC4, 0xCC }, { 0xC5, 0xDD },
	{ 0xC6, 0xF2 }, { 0xC7, 0xF8 }, { 0xC8, 0xFA }, { 0xB0, 0x04 },
	{ 0xC1, 0x02 }, { 0xB0, 0x04 }, { 0xB5, 0x02 }, { 0xB6, 0x02 },
	{ 0xB0, 0x00 },
};

struct panel_desc {
	const struct drm_display_mode *display_mode;
	unsigned int bpc;
	unsigned int width_mm;
	unsigned int height_mm;

	unsigned long mode_flags;
	enum mipi_dsi_pixel_format format;
	unsigned int lanes;
	const struct panel_cmd *on_cmds;
	unsigned int on_cmds_num;
};

struct panel_info {
	struct drm_panel base;
	struct mipi_dsi_device *link;
	const struct panel_desc *desc;

	struct gpio_desc *enable_gpio;
	struct gpio_desc *pp33_gpio;
	struct gpio_desc *pp18_gpio;
	struct gpio_desc *reset_gpio;	/* optional: gtaxl wires RESET separately */
	struct regulator *vdd;		/* optional: gtaxl LCD_1P8 */
	bool gtaxl_boe;			/* use the vendor BOE sequence */
	bool init_in_prepare;		/* gtaxl: DSI host first, init before video */
	struct mutex bl_lock;		/* guards DCS page+value sequence */
	bool bl_on;			/* panel enabled, DCS may be sent */
	struct backlight_device *bd;
};

static inline struct panel_info *to_panel_info(struct drm_panel *panel)
{
	return container_of(panel, struct panel_info, base);
}

static void disable_gpios(struct panel_info *pinfo)
{
	if (pinfo->reset_gpio)
		gpiod_set_value(pinfo->reset_gpio, 1);	/* assert reset */
	gpiod_set_value(pinfo->enable_gpio, 0);
	if (pinfo->pp33_gpio) gpiod_set_value(pinfo->pp33_gpio, 0);
	if (pinfo->pp18_gpio) gpiod_set_value(pinfo->pp18_gpio, 0);
}

static int send_mipi_cmds(struct drm_panel *panel, const struct panel_cmd *cmds)
{
	struct panel_info *pinfo = to_panel_info(panel);
	unsigned int num = pinfo->desc->on_cmds_num;
	unsigned int i = 0;
	int err;

	if (pinfo->gtaxl_boe) {
		cmds = gtaxl_boe_on_cmds;
		num = ARRAY_SIZE(gtaxl_boe_on_cmds);
	}

	for (i = 0; i < num; i++) {
		err = mipi_dsi_dcs_write_buffer(pinfo->link, &cmds[i],
						sizeof(struct panel_cmd));

		if (err < 0)
			return err;
	}

	return 0;
}

/*
 * TEMP D55: read the display driver IC's registers back after the init
 * sequence, to see whether a screen on with dull colours differs from a good
 * one. Off unless regdump=1. The first dump is the reference.
 */
static bool regdump;
module_param(regdump, bool, 0644);

#define GTAXL_REGDUMP_BUDGET_MS	5000
#define GTAXL_REGDUMP_MAX_LINES	40

static void gtaxl_panel_regdump(struct panel_info *pinfo)
{
	static u8 base[ARRAY_SIZE(gtaxl_boe_on_cmds)];
	static unsigned int dumps, base_read;
	unsigned int i, j, read = 0, vs_table = 0, vs_base = 0, lines = 0;
	unsigned long end = jiffies + msecs_to_jiffies(GTAXL_REGDUMP_BUDGET_MS);
	u8 page = 0, sel = 0xff, cmd[2] = { 0xB0, 0x00 };
	struct device *dev = pinfo->base.dev;
	ssize_t ret;

	ret = mipi_dsi_set_maximum_return_packet_size(pinfo->link, 1);
	if (ret < 0) {
		dev_info(dev, "gtaxl-d55: set return size failed: %zd\n", ret);
		return;
	}
	dumps++;

	for (i = 0; i < ARRAY_SIZE(gtaxl_boe_on_cmds); i++) {
		u8 reg = gtaxl_boe_on_cmds[i].cmd;
		u8 want = gtaxl_boe_on_cmds[i].data;
		u8 later_page, got;

		if (reg == 0xB0) {
			page = want;
			continue;
		}

		/* only the last write to a register can be read back */
		later_page = page;
		for (j = i + 1; j < ARRAY_SIZE(gtaxl_boe_on_cmds); j++) {
			if ((u8)gtaxl_boe_on_cmds[j].cmd == 0xB0)
				later_page = gtaxl_boe_on_cmds[j].data;
			else if (later_page == page &&
				 (u8)gtaxl_boe_on_cmds[j].cmd == reg)
				break;
		}
		if (j < ARRAY_SIZE(gtaxl_boe_on_cmds))
			continue;

		if (time_after(jiffies, end))
			break;

		if (page != sel) {
			cmd[1] = page;
			ret = mipi_dsi_dcs_write_buffer(pinfo->link, cmd,
							sizeof(cmd));
			if (ret < 0)
				break;
			sel = page;
		}

		got = 0;
		ret = mipi_dsi_dcs_read(pinfo->link, reg, &got, 1);
		if (ret != 1) {
			dev_info(dev, "gtaxl-d55: read p%02x r%02x failed: %zd\n",
				 page, reg, ret);
			break;
		}

		if (got != want)
			vs_table++;
		if (dumps == 1) {
			base[i] = got;
			if (got != want && lines++ < GTAXL_REGDUMP_MAX_LINES)
				dev_info(dev, "gtaxl-d55: p%02x r%02x table %02x read %02x\n",
					 page, reg, want, got);
		} else if (read < base_read && got != base[i]) {
			vs_base++;
			if (lines++ < GTAXL_REGDUMP_MAX_LINES)
				dev_info(dev, "gtaxl-d55: p%02x r%02x first %02x now %02x\n",
					 page, reg, base[i], got);
		}
		read++;
	}

	if (dumps == 1)
		base_read = read;

	dev_info(dev, "gtaxl-d55: dump %u read %u differ_from_table %u differ_from_first %u\n",
		 dumps, read, vs_table, vs_base);

	/* leave page 0 selected, as the init sequence does */
	cmd[1] = 0x00;
	ret = mipi_dsi_dcs_write_buffer(pinfo->link, cmd, sizeof(cmd));
	if (ret < 0)
		dev_err(dev, "gtaxl-d55: failed to restore page 0: %zd\n", ret);
}

static int gtaxl_panel_set_brightness(struct panel_info *pinfo, int level)
{
	u8 page4[2] = GTAXL_BL_DDI_PAGE4;
	u8 bl[2] = { 0xB8, 0x00 };
	int err;

	mutex_lock(&pinfo->bl_lock);
	if (!pinfo->bl_on) {
		mutex_unlock(&pinfo->bl_lock);
		return 0;
	}
	level = clamp(level, 0, GTAXL_BL_UI_MAX);
	bl[1] = gtaxl_brightness_table[level];

	err = mipi_dsi_dcs_write_buffer(pinfo->link, page4, sizeof(page4));
	if (err >= 0)
		err = mipi_dsi_dcs_write_buffer(pinfo->link, bl, sizeof(bl));
	mutex_unlock(&pinfo->bl_lock);

	return err < 0 ? err : 0;
}

static int gtaxl_bl_update_status(struct backlight_device *bd)
{
	struct panel_info *pinfo = bl_get_data(bd);

	return gtaxl_panel_set_brightness(pinfo, backlight_get_brightness(bd));
}

static int gtaxl_bl_get_brightness(struct backlight_device *bd)
{
	return backlight_get_brightness(bd);
}

static const struct backlight_ops gtaxl_bl_ops = {
	.update_status = gtaxl_bl_update_status,
	.get_brightness = gtaxl_bl_get_brightness,
};

static int boe_panel_disable(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);
	int err;

	if (pinfo->bd) {
		mutex_lock(&pinfo->bl_lock);
		pinfo->bl_on = false;
		mutex_unlock(&pinfo->bl_lock);
	}

	if (pinfo->gtaxl_boe) {
		/* ROM 3.18 hx8279d_exit(): SEQ_TABLE_0 + SEQ_DISPLAY_OFF
		 * (0xB3 0x8C = display off, BL off). Generic DCS 0x28 is
		 * not part of the vendor contract for this DDI. */
		static const u8 page0[] = { 0xB0, 0x00 };
		static const u8 off[] = { 0xB3, 0x8C };

		err = mipi_dsi_dcs_write_buffer(pinfo->link, page0, sizeof(page0));
		if (err >= 0)
			err = mipi_dsi_dcs_write_buffer(pinfo->link, off, sizeof(off));
	} else {
		err = mipi_dsi_dcs_set_display_off(pinfo->link);
	}
	if (err < 0) {
		dev_err(panel->dev, "failed to set display off: %d\n", err);
		return err;
	}

	return 0;
}

static int boe_panel_unprepare(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);
	int err;

	if (pinfo->gtaxl_boe) {
		/* ROM 3.18 hx8279d_exit(): 50ms, SEQ_TABLE_0 + SEQ_SLEEP_IN
		 * (0xB2 0x00), 120ms, then panel power off. */
		static const u8 page0[] = { 0xB0, 0x00 };
		static const u8 sleep_in[] = { 0xB2, 0x00 };

		msleep(50);
		err = mipi_dsi_dcs_write_buffer(pinfo->link, page0, sizeof(page0));
		if (err >= 0)
			err = mipi_dsi_dcs_write_buffer(pinfo->link, sleep_in,
							sizeof(sleep_in));
		if (err < 0)
			dev_err(panel->dev, "failed to enter vendor sleep mode: %d\n", err);
		msleep(120);
	} else {
		err = mipi_dsi_dcs_set_display_off(pinfo->link);
		if (err < 0)
			dev_err(panel->dev, "failed to set display off: %d\n", err);

		err = mipi_dsi_dcs_enter_sleep_mode(pinfo->link);
		if (err < 0)
			dev_err(panel->dev, "failed to enter sleep mode: %d\n", err);

		/* sleep_mode_delay: 1ms - 2ms */
		usleep_range(1000, 2000);
	}

	disable_gpios(pinfo);

	if (pinfo->vdd) {
		usleep_range(10000, 11000);
		regulator_disable(pinfo->vdd);
	}

	return 0;
}

/*
 * TEMP D57: ROM 3.18 sends this DDI's init table in high speed mode, this
 * driver in low power mode. init_hs=1 sends it in high speed mode from the
 * next screen on. Off by default.
 */
static bool init_hs = true;
module_param(init_hs, bool, 0644);

static int boe_panel_prepare(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);
	unsigned long lpm;
	bool hs;
	int err;

	if (pinfo->reset_gpio) {
		/*
		 * gtaxl (stock decon_board sequence): LCD_1P8 on, 10ms, buck
		 * enable high once, 15ms, then RESET pulse high/low/high
		 * (physical) with 10ms steps. reset-gpios is active-low, so
		 * logical 0 = released.
		 */
		if (pinfo->vdd) {
			err = regulator_enable(pinfo->vdd);
			if (err)
				return err;
		}
		usleep_range(10000, 11000);
		gpiod_set_value(pinfo->enable_gpio, 1);
		usleep_range(15000, 16000);

		/*
		 * Stock dsim_enable() initialises the link (lanes in LP-11)
		 * before the reset pulse. Exynos DSIM only does that on the
		 * first transfer, so send a NOP before the pulse.
		 */
		err = mipi_dsi_dcs_nop(pinfo->link);
		if (err < 0) {
			dev_err(panel->dev, "failed to start DSI link: %d\n", err);
			goto poweroff;
		}

		gpiod_set_value(pinfo->reset_gpio, 0);
		usleep_range(10000, 11000);
		gpiod_set_value(pinfo->reset_gpio, 1);
		usleep_range(10000, 11000);
		gpiod_set_value(pinfo->reset_gpio, 0);
		usleep_range(10000, 11000);
		goto send_init;
	}

	if (pinfo->pp18_gpio) gpiod_set_value(pinfo->pp18_gpio, 1);
	/* T1: 5ms - 6ms */
	usleep_range(5000, 6000);
	if (pinfo->pp33_gpio) gpiod_set_value(pinfo->pp33_gpio, 1);

	/* reset sequence */
	/* T2: 14ms - 15ms */
	usleep_range(14000, 15000);
	gpiod_set_value(pinfo->enable_gpio, 1);

	/* T3: 1ms - 2ms */
	usleep_range(1000, 2000);
	gpiod_set_value(pinfo->enable_gpio, 0);

	/* T4: 1ms - 2ms */
	usleep_range(1000, 2000);
	gpiod_set_value(pinfo->enable_gpio, 1);

	/* T5: 5ms - 6ms */
	usleep_range(5000, 6000);

	/* boards without reset-gpios (gtanotexl): init stays in enable() */
	if (!pinfo->init_in_prepare)
		return 0;

send_init:
	/*
	 * prepare_prev_first is set in panel_add(): the DSI host bridge is
	 * pre-enabled (DSIM_STATE_ENABLED, clocks/PHY up) before this runs, so
	 * the vendor init code can be sent here, while the host is still in
	 * command (LP) mode and video output has not been started. Sending it
	 * from enable() put the DCS burst on the link while the host was
	 * already streaming video and ended in an SError panic.
	 */
	hs = pinfo->gtaxl_boe && READ_ONCE(init_hs);
	lpm = pinfo->link->mode_flags & MIPI_DSI_MODE_LPM;
	if (hs)
		pinfo->link->mode_flags &= ~MIPI_DSI_MODE_LPM;

	err = send_mipi_cmds(panel, pinfo->desc->on_cmds);
	pinfo->link->mode_flags |= lpm;
	if (hs)
		dev_info(panel->dev, "gtaxl-d57: init sent in HS mode: %d\n",
			 err < 0 ? err : 0);
	if (err < 0) {
		dev_err(panel->dev, "failed to send DCS Init Code: %d\n", err);
		goto poweroff;
	}

	/* ROM 3.18 hx8279d_init() ends with 110ms after the backlight table;
	 * there is no generic DCS 0x11 (sleep out) in the vendor sequence. */
	if (pinfo->gtaxl_boe) {
		msleep(110);
		if (READ_ONCE(regdump))
			gtaxl_panel_regdump(pinfo);
		return 0;
	}

	err = mipi_dsi_dcs_exit_sleep_mode(pinfo->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to exit sleep mode: %d\n", err);
		goto poweroff;
	}

	/* T6: 120ms - 121ms */
	usleep_range(120000, 121000);

	return 0;

poweroff:
	disable_gpios(pinfo);
	return err;
}

static int boe_panel_enable(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);
	int ret;

	if (!pinfo->init_in_prepare) {
		/* legacy flow: DSI host is enabled now, send the init code */
		ret = send_mipi_cmds(panel, pinfo->desc->on_cmds);
		if (ret < 0) {
			dev_err(panel->dev, "failed to send DCS Init Code: %d\n", ret);
			return ret;
		}

		ret = mipi_dsi_dcs_exit_sleep_mode(pinfo->link);
		if (ret < 0) {
			dev_err(panel->dev, "failed to exit sleep mode: %d\n", ret);
			return ret;
		}

		/* T6: 120ms - 121ms */
		usleep_range(120000, 121000);
	}

	if (pinfo->gtaxl_boe) {
		/* the vendor sequence left the display off through page 0 */
		static const u8 page0[] = { 0xB0, 0x00 };
		static const u8 on[] = { 0xB3, 0x08 };

		ret = mipi_dsi_dcs_write_buffer(pinfo->link, page0, sizeof(page0));
		if (ret >= 0)
			ret = mipi_dsi_dcs_write_buffer(pinfo->link, on, sizeof(on));
	} else {
		ret = mipi_dsi_dcs_set_display_on(pinfo->link);
	}
	if (ret < 0) {
		dev_err(panel->dev, "failed to set display on: %d\n", ret);
		return ret;
	}

	/* T7: 20ms - 21ms, the vendor driver waits 40ms */
	if (pinfo->gtaxl_boe)
		usleep_range(40000, 41000);
	else
		usleep_range(20000, 21000);

	if (pinfo->bd) {
		mutex_lock(&pinfo->bl_lock);
		pinfo->bl_on = true;
		mutex_unlock(&pinfo->bl_lock);
		backlight_update_status(pinfo->bd);
	}

	return 0;
}

static int boe_panel_get_modes(struct drm_panel *panel,
			       struct drm_connector *connector)
{
	struct panel_info *pinfo = to_panel_info(panel);
	const struct drm_display_mode *m = pinfo->desc->display_mode;
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, m);
	if (!mode) {
		dev_err(pinfo->base.dev, "failed to add mode %ux%u@%u\n",
			m->hdisplay, m->vdisplay, drm_mode_vrefresh(m));
		return -ENOMEM;
	}

	drm_mode_set_name(mode);

	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = pinfo->desc->width_mm;
	connector->display_info.height_mm = pinfo->desc->height_mm;
	connector->display_info.bpc = pinfo->desc->bpc;

	return 1;
}

static const struct drm_panel_funcs panel_funcs = {
	.disable = boe_panel_disable,
	.unprepare = boe_panel_unprepare,
	.prepare = boe_panel_prepare,
	.enable = boe_panel_enable,
	.get_modes = boe_panel_get_modes,
};

/* Stock 3.18 hx8279d timing (exynos7870-gtaxl_common.dtsi):
 * timing,h-porch = <32 120 8>, timing,v-porch = <16 16 4>.
 * Mismatched porches make DECON assert VCLK_HOLD and stall at ~7Hz. */
static const struct drm_display_mode default_display_mode = {
	.clock = 159610,
	.hdisplay = 1200,
	.hsync_start = 1200 + 120,
	.hsync_end = 1200 + 120 + 8,
	.htotal = 1200 + 120 + 8 + 32,
	.vdisplay = 1920,
	.vsync_start = 1920 + 16,
	.vsync_end = 1920 + 16 + 4,
	.vtotal = 1920 + 16 + 4 + 16,
};

/* 8 inch */
static const struct panel_cmd boe_himax8279d8p_on_cmds[] = {
	{ 0xB0, 0x05 },
	{ 0xB1, 0xE5 },
	{ 0xB3, 0x52 },
	{ 0xC0, 0x00 },
	{ 0xC2, 0x57 },
	{ 0xD9, 0x85 },
	{ 0xB0, 0x01 },
	{ 0xC8, 0x00 },
	{ 0xC9, 0x00 },
	{ 0xCC, 0x26 },
	{ 0xCD, 0x26 },
	{ 0xDC, 0x00 },
	{ 0xDD, 0x00 },
	{ 0xE0, 0x26 },
	{ 0xE1, 0x26 },
	{ 0xB0, 0x03 },
	{ 0xC3, 0x2A },
	{ 0xE7, 0x2A },
	{ 0xC5, 0x2A },
	{ 0xDE, 0x2A },
	{ 0xBC, 0x02 },
	{ 0xCB, 0x02 },
	{ 0xB0, 0x00 },
	{ 0xB6, 0x03 },
	{ 0xBA, 0x8B },
	{ 0xBF, 0x15 },
	{ 0xC0, 0x18 },
	{ 0xC2, 0x14 },
	{ 0xC3, 0x02 },
	{ 0xC4, 0x14 },
	{ 0xC5, 0x02 },
	{ 0xCC, 0x0A },
	{ 0xB0, 0x06 },
	{ 0xC0, 0xA5 },
	{ 0xD5, 0x20 },
	{ 0xC0, 0x00 },
	{ 0xB0, 0x02 },
	{ 0xC0, 0x00 },
	{ 0xC1, 0x02 },
	{ 0xC2, 0x06 },
	{ 0xC3, 0x16 },
	{ 0xC4, 0x0E },
	{ 0xC5, 0x18 },
	{ 0xC6, 0x26 },
	{ 0xC7, 0x32 },
	{ 0xC8, 0x3F },
	{ 0xC9, 0x3F },
	{ 0xCA, 0x3F },
	{ 0xCB, 0x3F },
	{ 0xCC, 0x3D },
	{ 0xCD, 0x2F },
	{ 0xCE, 0x2F },
	{ 0xCF, 0x2F },
	{ 0xD0, 0x07 },
	{ 0xD2, 0x00 },
	{ 0xD3, 0x02 },
	{ 0xD4, 0x06 },
	{ 0xD5, 0x12 },
	{ 0xD6, 0x0A },
	{ 0xD7, 0x14 },
	{ 0xD8, 0x22 },
	{ 0xD9, 0x2E },
	{ 0xDA, 0x3D },
	{ 0xDB, 0x3F },
	{ 0xDC, 0x3F },
	{ 0xDD, 0x3F },
	{ 0xDE, 0x3D },
	{ 0xDF, 0x2F },
	{ 0xE0, 0x2F },
	{ 0xE1, 0x2F },
	{ 0xE2, 0x07 },
	{ 0xB0, 0x07 },
	{ 0xB1, 0x18 },
	{ 0xB2, 0x19 },
	{ 0xB3, 0x2E },
	{ 0xB4, 0x52 },
	{ 0xB5, 0x72 },
	{ 0xB6, 0x8C },
	{ 0xB7, 0xBD },
	{ 0xB8, 0xEB },
	{ 0xB9, 0x47 },
	{ 0xBA, 0x96 },
	{ 0xBB, 0x1E },
	{ 0xBC, 0x90 },
	{ 0xBD, 0x93 },
	{ 0xBE, 0xFA },
	{ 0xBF, 0x56 },
	{ 0xC0, 0x8C },
	{ 0xC1, 0xB7 },
	{ 0xC2, 0xCC },
	{ 0xC3, 0xDF },
	{ 0xC4, 0xE8 },
	{ 0xC5, 0xF0 },
	{ 0xC6, 0xF8 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x5A },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x08 },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x15 },
	{ 0xB3, 0x2D },
	{ 0xB4, 0x51 },
	{ 0xB5, 0x72 },
	{ 0xB6, 0x8D },
	{ 0xB7, 0xBE },
	{ 0xB8, 0xED },
	{ 0xB9, 0x4A },
	{ 0xBA, 0x9A },
	{ 0xBB, 0x23 },
	{ 0xBC, 0x95 },
	{ 0xBD, 0x98 },
	{ 0xBE, 0xFF },
	{ 0xBF, 0x59 },
	{ 0xC0, 0x8E },
	{ 0xC1, 0xB9 },
	{ 0xC2, 0xCD },
	{ 0xC3, 0xDF },
	{ 0xC4, 0xE8 },
	{ 0xC5, 0xF0 },
	{ 0xC6, 0xF8 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x5A },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x09 },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x2C },
	{ 0xB3, 0x36 },
	{ 0xB4, 0x53 },
	{ 0xB5, 0x73 },
	{ 0xB6, 0x8E },
	{ 0xB7, 0xC0 },
	{ 0xB8, 0xEF },
	{ 0xB9, 0x4C },
	{ 0xBA, 0x9D },
	{ 0xBB, 0x25 },
	{ 0xBC, 0x96 },
	{ 0xBD, 0x9A },
	{ 0xBE, 0x01 },
	{ 0xBF, 0x59 },
	{ 0xC0, 0x8E },
	{ 0xC1, 0xB9 },
	{ 0xC2, 0xCD },
	{ 0xC3, 0xDF },
	{ 0xC4, 0xE8 },
	{ 0xC5, 0xF0 },
	{ 0xC6, 0xF8 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x5A },
	{ 0xCC, 0xBF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x0A },
	{ 0xB1, 0x18 },
	{ 0xB2, 0x19 },
	{ 0xB3, 0x2E },
	{ 0xB4, 0x52 },
	{ 0xB5, 0x72 },
	{ 0xB6, 0x8C },
	{ 0xB7, 0xBD },
	{ 0xB8, 0xEB },
	{ 0xB9, 0x47 },
	{ 0xBA, 0x96 },
	{ 0xBB, 0x1E },
	{ 0xBC, 0x90 },
	{ 0xBD, 0x93 },
	{ 0xBE, 0xFA },
	{ 0xBF, 0x56 },
	{ 0xC0, 0x8C },
	{ 0xC1, 0xB7 },
	{ 0xC2, 0xCC },
	{ 0xC3, 0xDF },
	{ 0xC4, 0xE8 },
	{ 0xC5, 0xF0 },
	{ 0xC6, 0xF8 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x5A },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x0B },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x15 },
	{ 0xB3, 0x2D },
	{ 0xB4, 0x51 },
	{ 0xB5, 0x72 },
	{ 0xB6, 0x8D },
	{ 0xB7, 0xBE },
	{ 0xB8, 0xED },
	{ 0xB9, 0x4A },
	{ 0xBA, 0x9A },
	{ 0xBB, 0x23 },
	{ 0xBC, 0x95 },
	{ 0xBD, 0x98 },
	{ 0xBE, 0xFF },
	{ 0xBF, 0x59 },
	{ 0xC0, 0x8E },
	{ 0xC1, 0xB9 },
	{ 0xC2, 0xCD },
	{ 0xC3, 0xDF },
	{ 0xC4, 0xE8 },
	{ 0xC5, 0xF0 },
	{ 0xC6, 0xF8 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x5A },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x0C },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x2C },
	{ 0xB3, 0x36 },
	{ 0xB4, 0x53 },
	{ 0xB5, 0x73 },
	{ 0xB6, 0x8E },
	{ 0xB7, 0xC0 },
	{ 0xB8, 0xEF },
	{ 0xB9, 0x4C },
	{ 0xBA, 0x9D },
	{ 0xBB, 0x25 },
	{ 0xBC, 0x96 },
	{ 0xBD, 0x9A },
	{ 0xBE, 0x01 },
	{ 0xBF, 0x59 },
	{ 0xC0, 0x8E },
	{ 0xC1, 0xB9 },
	{ 0xC2, 0xCD },
	{ 0xC3, 0xDF },
	{ 0xC4, 0xE8 },
	{ 0xC5, 0xF0 },
	{ 0xC6, 0xF8 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x5A },
	{ 0xCC, 0xBF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x04 },
	{ 0xB5, 0x02 },
	{ 0xB6, 0x01 },
};

static const struct panel_desc boe_himax8279d8p_panel_desc = {
	.display_mode = &default_display_mode,
	.bpc = 8,
	.width_mm = 107,
	.height_mm = 172,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
			MIPI_DSI_CLOCK_NON_CONTINUOUS | MIPI_DSI_MODE_LPM,
	.format = MIPI_DSI_FMT_RGB888,
	.lanes = 4,
	.on_cmds = boe_himax8279d8p_on_cmds,
	.on_cmds_num = 260,
};

/* 10 inch */
static const struct panel_cmd boe_himax8279d10p_on_cmds[] = {
	{ 0xB0, 0x05 },
	{ 0xB1, 0xE5 },
	{ 0xB3, 0x52 },
	{ 0xB0, 0x00 },
	{ 0xB6, 0x03 },
	{ 0xBA, 0x8B },
	{ 0xBF, 0x1A },
	{ 0xC0, 0x0F },
	{ 0xC2, 0x0C },
	{ 0xC3, 0x02 },
	{ 0xC4, 0x0C },
	{ 0xC5, 0x02 },
	{ 0xB0, 0x01 },
	{ 0xE0, 0x26 },
	{ 0xE1, 0x26 },
	{ 0xDC, 0x00 },
	{ 0xDD, 0x00 },
	{ 0xCC, 0x26 },
	{ 0xCD, 0x26 },
	{ 0xC8, 0x00 },
	{ 0xC9, 0x00 },
	{ 0xD2, 0x03 },
	{ 0xD3, 0x03 },
	{ 0xE6, 0x04 },
	{ 0xE7, 0x04 },
	{ 0xC4, 0x09 },
	{ 0xC5, 0x09 },
	{ 0xD8, 0x0A },
	{ 0xD9, 0x0A },
	{ 0xC2, 0x0B },
	{ 0xC3, 0x0B },
	{ 0xD6, 0x0C },
	{ 0xD7, 0x0C },
	{ 0xC0, 0x05 },
	{ 0xC1, 0x05 },
	{ 0xD4, 0x06 },
	{ 0xD5, 0x06 },
	{ 0xCA, 0x07 },
	{ 0xCB, 0x07 },
	{ 0xDE, 0x08 },
	{ 0xDF, 0x08 },
	{ 0xB0, 0x02 },
	{ 0xC0, 0x00 },
	{ 0xC1, 0x0D },
	{ 0xC2, 0x17 },
	{ 0xC3, 0x26 },
	{ 0xC4, 0x31 },
	{ 0xC5, 0x1C },
	{ 0xC6, 0x2C },
	{ 0xC7, 0x33 },
	{ 0xC8, 0x31 },
	{ 0xC9, 0x37 },
	{ 0xCA, 0x37 },
	{ 0xCB, 0x37 },
	{ 0xCC, 0x39 },
	{ 0xCD, 0x2E },
	{ 0xCE, 0x2F },
	{ 0xCF, 0x2F },
	{ 0xD0, 0x07 },
	{ 0xD2, 0x00 },
	{ 0xD3, 0x0D },
	{ 0xD4, 0x17 },
	{ 0xD5, 0x26 },
	{ 0xD6, 0x31 },
	{ 0xD7, 0x3F },
	{ 0xD8, 0x3F },
	{ 0xD9, 0x3F },
	{ 0xDA, 0x3F },
	{ 0xDB, 0x37 },
	{ 0xDC, 0x37 },
	{ 0xDD, 0x37 },
	{ 0xDE, 0x39 },
	{ 0xDF, 0x2E },
	{ 0xE0, 0x2F },
	{ 0xE1, 0x2F },
	{ 0xE2, 0x07 },
	{ 0xB0, 0x03 },
	{ 0xC8, 0x0B },
	{ 0xC9, 0x07 },
	{ 0xC3, 0x00 },
	{ 0xE7, 0x00 },
	{ 0xC5, 0x2A },
	{ 0xDE, 0x2A },
	{ 0xCA, 0x43 },
	{ 0xC9, 0x07 },
	{ 0xE4, 0xC0 },
	{ 0xE5, 0x0D },
	{ 0xCB, 0x01 },
	{ 0xBC, 0x01 },
	{ 0xB0, 0x06 },
	{ 0xB8, 0xA5 },
	{ 0xC0, 0xA5 },
	{ 0xC7, 0x0F },
	{ 0xD5, 0x32 },
	{ 0xB8, 0x00 },
	{ 0xC0, 0x00 },
	{ 0xBC, 0x00 },
	{ 0xB0, 0x07 },
	{ 0xB1, 0x00 },
	{ 0xB2, 0x05 },
	{ 0xB3, 0x10 },
	{ 0xB4, 0x22 },
	{ 0xB5, 0x36 },
	{ 0xB6, 0x4A },
	{ 0xB7, 0x6C },
	{ 0xB8, 0x9A },
	{ 0xB9, 0xD7 },
	{ 0xBA, 0x17 },
	{ 0xBB, 0x92 },
	{ 0xBC, 0x15 },
	{ 0xBD, 0x18 },
	{ 0xBE, 0x8C },
	{ 0xBF, 0x00 },
	{ 0xC0, 0x3A },
	{ 0xC1, 0x72 },
	{ 0xC2, 0x8C },
	{ 0xC3, 0xA5 },
	{ 0xC4, 0xB1 },
	{ 0xC5, 0xBE },
	{ 0xC6, 0xCA },
	{ 0xC7, 0xD1 },
	{ 0xC8, 0xD4 },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x16 },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x08 },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x05 },
	{ 0xB3, 0x11 },
	{ 0xB4, 0x24 },
	{ 0xB5, 0x39 },
	{ 0xB6, 0x4E },
	{ 0xB7, 0x72 },
	{ 0xB8, 0xA3 },
	{ 0xB9, 0xE1 },
	{ 0xBA, 0x25 },
	{ 0xBB, 0xA8 },
	{ 0xBC, 0x2E },
	{ 0xBD, 0x32 },
	{ 0xBE, 0xAD },
	{ 0xBF, 0x28 },
	{ 0xC0, 0x63 },
	{ 0xC1, 0x9B },
	{ 0xC2, 0xB5 },
	{ 0xC3, 0xCF },
	{ 0xC4, 0xDB },
	{ 0xC5, 0xE8 },
	{ 0xC6, 0xF5 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x16 },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x09 },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x04 },
	{ 0xB3, 0x0F },
	{ 0xB4, 0x22 },
	{ 0xB5, 0x37 },
	{ 0xB6, 0x4D },
	{ 0xB7, 0x71 },
	{ 0xB8, 0xA2 },
	{ 0xB9, 0xE1 },
	{ 0xBA, 0x26 },
	{ 0xBB, 0xA9 },
	{ 0xBC, 0x2F },
	{ 0xBD, 0x33 },
	{ 0xBE, 0xAC },
	{ 0xBF, 0x24 },
	{ 0xC0, 0x5D },
	{ 0xC1, 0x94 },
	{ 0xC2, 0xAC },
	{ 0xC3, 0xC5 },
	{ 0xC4, 0xD1 },
	{ 0xC5, 0xDC },
	{ 0xC6, 0xE8 },
	{ 0xC7, 0xED },
	{ 0xC8, 0xF0 },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x16 },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x0A },
	{ 0xB1, 0x00 },
	{ 0xB2, 0x05 },
	{ 0xB3, 0x10 },
	{ 0xB4, 0x22 },
	{ 0xB5, 0x36 },
	{ 0xB6, 0x4A },
	{ 0xB7, 0x6C },
	{ 0xB8, 0x9A },
	{ 0xB9, 0xD7 },
	{ 0xBA, 0x17 },
	{ 0xBB, 0x92 },
	{ 0xBC, 0x15 },
	{ 0xBD, 0x18 },
	{ 0xBE, 0x8C },
	{ 0xBF, 0x00 },
	{ 0xC0, 0x3A },
	{ 0xC1, 0x72 },
	{ 0xC2, 0x8C },
	{ 0xC3, 0xA5 },
	{ 0xC4, 0xB1 },
	{ 0xC5, 0xBE },
	{ 0xC6, 0xCA },
	{ 0xC7, 0xD1 },
	{ 0xC8, 0xD4 },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x16 },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x0B },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x05 },
	{ 0xB3, 0x11 },
	{ 0xB4, 0x24 },
	{ 0xB5, 0x39 },
	{ 0xB6, 0x4E },
	{ 0xB7, 0x72 },
	{ 0xB8, 0xA3 },
	{ 0xB9, 0xE1 },
	{ 0xBA, 0x25 },
	{ 0xBB, 0xA8 },
	{ 0xBC, 0x2E },
	{ 0xBD, 0x32 },
	{ 0xBE, 0xAD },
	{ 0xBF, 0x28 },
	{ 0xC0, 0x63 },
	{ 0xC1, 0x9B },
	{ 0xC2, 0xB5 },
	{ 0xC3, 0xCF },
	{ 0xC4, 0xDB },
	{ 0xC5, 0xE8 },
	{ 0xC6, 0xF5 },
	{ 0xC7, 0xFA },
	{ 0xC8, 0xFC },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x16 },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
	{ 0xB0, 0x0C },
	{ 0xB1, 0x04 },
	{ 0xB2, 0x04 },
	{ 0xB3, 0x0F },
	{ 0xB4, 0x22 },
	{ 0xB5, 0x37 },
	{ 0xB6, 0x4D },
	{ 0xB7, 0x71 },
	{ 0xB8, 0xA2 },
	{ 0xB9, 0xE1 },
	{ 0xBA, 0x26 },
	{ 0xBB, 0xA9 },
	{ 0xBC, 0x2F },
	{ 0xBD, 0x33 },
	{ 0xBE, 0xAC },
	{ 0xBF, 0x24 },
	{ 0xC0, 0x5D },
	{ 0xC1, 0x94 },
	{ 0xC2, 0xAC },
	{ 0xC3, 0xC5 },
	{ 0xC4, 0xD1 },
	{ 0xC5, 0xDC },
	{ 0xC6, 0xE8 },
	{ 0xC7, 0xED },
	{ 0xC8, 0xF0 },
	{ 0xC9, 0x00 },
	{ 0xCA, 0x00 },
	{ 0xCB, 0x16 },
	{ 0xCC, 0xAF },
	{ 0xCD, 0xFF },
	{ 0xCE, 0xFF },
};

static const struct panel_desc boe_himax8279d10p_panel_desc = {
	.display_mode = &default_display_mode,
	.bpc = 8,
	.width_mm = 135,
	.height_mm = 216,
	/* Match stock 3.18 dsim_reg_set_config(): BURST_MODE, HFP_DISABLE,
	 * SYNC_INFORM=0, CLKLANE_STOP_START. Non-burst sync-pulse mode
	 * stalls the DSI video path and causes DECON VCLK_HOLD backpressure. */
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
			MIPI_DSI_MODE_VIDEO_NO_HFP |
			MIPI_DSI_CLOCK_NON_CONTINUOUS | MIPI_DSI_MODE_LPM,
	.format = MIPI_DSI_FMT_RGB888,
	.lanes = 4,
	.on_cmds = boe_himax8279d10p_on_cmds,
	.on_cmds_num = 283,
};

static const struct of_device_id panel_of_match[] = {
	{
		.compatible = "boe,himax8279d8p",
		.data = &boe_himax8279d8p_panel_desc,
	},
	{
		.compatible = "boe,himax8279d10p",
		.data = &boe_himax8279d10p_panel_desc,
	},
	{
		/* sentinel */
	}
};
MODULE_DEVICE_TABLE(of, panel_of_match);

/*
 * The bootloader reports the glass in "lcdtype=". Read its own bootargs, as
 * CONFIG_CMDLINE_FORCE replaces the kernel command line with a fixed value.
 * Only BOE (low byte 0) is switched; anything else keeps the generic table.
 */
static bool gtaxl_panel_is_boe(struct device *dev)
{
	const char *args = NULL;
	int lcdtype = 0;
	char *opt;

	if (!of_property_read_string(of_chosen, "bootargs", &args))
		args = strstr(args, "lcdtype=");
	if (!args) {
		dev_warn(dev, "gtaxl: no lcdtype, generic init table\n");
		return false;
	}

	opt = (char *)args + strlen("lcdtype=");
	get_option(&opt, &lcdtype);
	dev_info(dev, "gtaxl: lcdtype %#x, %s init table\n", lcdtype,
		 lcdtype & 0xff ? "generic" : "vendor BOE");

	return !(lcdtype & 0xff);
}

static int panel_add(struct panel_info *pinfo)
{
	struct device *dev = &pinfo->link->dev;
	int ret;

	/* On gtaxl the panel rails are regulators (LCD_1P8), not GPIOs.
	 * Make pp18/pp33 optional so the panel can probe without them. */
	pinfo->pp18_gpio = devm_gpiod_get_optional(dev, "pp18", GPIOD_OUT_HIGH);
	if (IS_ERR(pinfo->pp18_gpio))
		return dev_err_probe(dev, PTR_ERR(pinfo->pp18_gpio),
				     "failed to get pp18 gpio\n");

	pinfo->pp33_gpio = devm_gpiod_get_optional(dev, "pp33", GPIOD_OUT_HIGH);
	if (IS_ERR(pinfo->pp33_gpio))
		return dev_err_probe(dev, PTR_ERR(pinfo->pp33_gpio),
				     "failed to get pp33 gpio\n");

	pinfo->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(pinfo->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(pinfo->reset_gpio),
				     "failed to get reset gpio\n");

	pinfo->vdd = devm_regulator_get_optional(dev, "vdd");
	if (IS_ERR(pinfo->vdd)) {
		if (PTR_ERR(pinfo->vdd) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(pinfo->vdd),
					     "failed to get vdd supply\n");
		pinfo->vdd = NULL;
	}

	pinfo->enable_gpio = devm_gpiod_get(dev, "enable", GPIOD_OUT_HIGH);
	if (IS_ERR(pinfo->enable_gpio)) {
		return	dev_err_probe(dev, PTR_ERR(pinfo->enable_gpio),
						 "failed to get enable gpio\n");
	}

	mutex_init(&pinfo->bl_lock);
	if (of_machine_is_compatible("samsung,gtaxllte") ||
	    of_machine_is_compatible("samsung,gtaxlwifi")) {
		pinfo->gtaxl_boe = gtaxl_panel_is_boe(dev);
		pinfo->bd = devm_backlight_device_register(dev, "panel", dev,
						pinfo, &gtaxl_bl_ops, NULL);
		if (IS_ERR(pinfo->bd))
			return dev_err_probe(dev, PTR_ERR(pinfo->bd),
					     "failed to register DCS backlight\n");
		pinfo->bd->props.max_brightness = GTAXL_BL_UI_MAX;
		pinfo->bd->props.brightness = GTAXL_BL_UI_DEFAULT;
	} else {
		ret = drm_panel_of_backlight(&pinfo->base);
		if (ret)
			return ret;
	}

	if (pinfo->reset_gpio) {
		pinfo->init_in_prepare = true;
		pinfo->base.prepare_prev_first = true;
	}

	drm_panel_add(&pinfo->base);

	return 0;
}

static int panel_probe(struct mipi_dsi_device *dsi)
{
	struct panel_info *pinfo;
	const struct panel_desc *desc;
	int err;

	pinfo = devm_drm_panel_alloc(&dsi->dev, __typeof(*pinfo), base,
				     &panel_funcs, DRM_MODE_CONNECTOR_DSI);

	if (IS_ERR(pinfo))
		return PTR_ERR(pinfo);

	desc = of_device_get_match_data(&dsi->dev);
	dsi->mode_flags = desc->mode_flags;
	dsi->format = desc->format;
	dsi->lanes = desc->lanes;
	pinfo->desc = desc;

	pinfo->link = dsi;
	mipi_dsi_set_drvdata(dsi, pinfo);

	err = panel_add(pinfo);
	if (err < 0)
		return err;

	err = mipi_dsi_attach(dsi);
	if (err < 0)
		drm_panel_remove(&pinfo->base);

	return err;
}

static void panel_remove(struct mipi_dsi_device *dsi)
{
	struct panel_info *pinfo = mipi_dsi_get_drvdata(dsi);
	int err;

	err = mipi_dsi_detach(dsi);
	if (err < 0)
		dev_err(&dsi->dev, "failed to detach from DSI host: %d\n", err);

	drm_panel_remove(&pinfo->base);
}

static struct mipi_dsi_driver panel_driver = {
	.driver = {
		.name = "panel-boe-himax8279d",
		.of_match_table = panel_of_match,
	},
	.probe = panel_probe,
	.remove = panel_remove,
};
module_mipi_dsi_driver(panel_driver);

MODULE_AUTHOR("Jerry Han <jerry.han.hq@gmail.com>");
MODULE_DESCRIPTION("Boe Himax8279d driver");
MODULE_LICENSE("GPL v2");
