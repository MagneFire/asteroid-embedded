/* Fossil Gen 6 (hoki): SDA429W with a PM660. */
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"

static const char *const firmware_dirs[] = { "/firmware/", NULL };

/* The vendor's on-commands up to sleep out, without its brightness of 0
 * (51 00): the level is set before a wake and would be lost. */
/* clang-format off */
static const struct dcs_step panel_wake[] = {
	{ 0xfe, 1, 0, { 0x01 } }, { 0x0a, 1, 0, { 0xf0 } }, { 0xfe, 1, 0, { 0x00 } },
	{ 0x2a, 4, 0, { 0x00, 0x1e, 0x01, 0xbd } }, { 0x2b, 4, 0, { 0x00, 0x00, 0x01, 0x9f } },
	{ 0x30, 4, 0, { 0x00, 0x00, 0x01, 0x9f } }, { 0x31, 4, 0, { 0x00, 0x1e, 0x01, 0xbd } },
	{ 0x12, 0, 0, { 0 } }, { 0x35, 1, 0, { 0x02 } }, { 0x53, 1, 0, { 0x20 } },
	{ 0x66, 1, 40, { 0x00 } }, { 0x63, 1, 0, { 0xff } },
};
/* clang-format on */
static const struct dcs_step idle_on[] = { { 0xfe, 1, 0, { 0x00 } }, { 0x39, 0, 30, { 0 } } };
static const struct dcs_step idle_off[] = { { 0xfe, 1, 0, { 0x00 } }, { 0x38, 0, 30, { 0 } } };

/* L13 feeds the touch controller's bus, the DSI PHY and the eMMC's I/O, so
 * the touch pins do not name it: nothing may switch it. */
const struct board board_hoki = {
	.name = "hoki",
	.compatible = "fossil,hoki",
	/* AUO 416x416 AMOLED in command mode on one lane. */
	.panel = {
		.width = 416, .height = 416, .lines = 420,
		.refresh_hz = 45, .te_gpio = 24, .round = true, .reset_gpio = 60,
		.enable_gpio = { 69 }, .lp_commands = true,
		.wake = panel_wake, .wake_n = ARRAY_SIZE(panel_wake),
		.idle_on = idle_on, .idle_on_n = ARRAY_SIZE(idle_on),
		.idle_off = idle_off, .idle_off_n = ARRAY_SIZE(idle_off),
		.io_ldo = 11, .io_uv = 1800000,
	},
	.firmware_dirs = firmware_dirs,
	.firmware_part = "vendor",
	.pmic_mpm = 62,
	.crash_to_fastboot = true,
	.hole_end = HOLE_429_END,
	.keys = { { .gpio = 35, .mpm = 11 } },
	.resin_key = true,
	.usb_phy_init = { 0x73, 0x3f, 0x7f },
	.touch = &touch_raydium,
	.touch_pins = { .i2c = { .bus = 4, .sda = 14, .scl = 15, .func = 3, .addr = 0x39 }, .range = 416,
			.irq = 65, .reset = 64, .mpm = 27 },
	.motor = &motor_pm660_erm,
	.motor_pins = { .vib_mv = 3200 },
};
