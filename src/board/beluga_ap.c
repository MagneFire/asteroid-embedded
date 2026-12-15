/* OPPO Watch (beluga) run by its APQ8009W, which has a PM660: the 46 mm
 * watch with a 402x476 panel and the 41 mm one with a 320x360 panel. For
 * now only the display, touch, vibrator, USB, the battery, the buttons,
 * the sensors behind the Apollo3 and Bluetooth are set up. */
#include "asteroid.h"
#include "display/display.h"
#include "soc/qcom/pm660_charge.h"

/* The GPU microcode is on the vendor partition. */
static const char *const firmware_dirs[] = { "/firmware/", NULL };

/* The vendor's cells: OPPO's charge current by temperature, and the
 * gauge's thermistor coefficients for each. */
static const struct pm660_cell cell_46 = {
	.name = "ATL 435 mAh",
	.mah = 435,
	.fcc_max_ma = 875,
	.icl_ma = 1500,
	.zone_ma = { 0, 175, 250, 375, 875, 425, 425, 100 },
	.therm_coeffs = { 0xa1, 0x50, 0xff },
};
static const struct pm660_cell cell_41 = {
	.name = "Desay 300 mAh",
	.mah = 300,
	.fcc_max_ma = 425,
	.icl_ma = 1500,
	.zone_ma = { 0, 75, 125, 275, 400, 75, 75, 75 },
	.therm_coeffs = { 0x9d, 0x50, 0xff },
};

/* The vendor's on-commands up to sleep out, sent again before each wake
 * in case the panel lost them asleep. */
static const struct dcs_step panel_wake_46[] = {
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x2a, 4, 0, { 0x00, 0x28, 0x01, 0xb9 } },
	{ 0x2b, 4, 0, { 0x00, 0x00, 0x01, 0xdb } },
	{ 0x31, 4, 0, { 0x00, 0x28, 0x01, 0xb9 } },
	{ 0x30, 4, 0, { 0x00, 0x01, 0x01, 0xda } },
	{ 0x12, 1, 0, { 0x00 } },
	{ 0x35, 1, 0, { 0x00 } },
	{ 0x53, 1, 0, { 0x20 } },
};
static const struct dcs_step panel_wake_41[] = {
	{ 0xfe, 1, 0, { 0x05 } },
	{ 0xa3, 1, 0, { 0x80 } },
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x2a, 4, 0, { 0x00, 0x14, 0x01, 0x53 } },
	{ 0x2b, 4, 0, { 0x00, 0x00, 0x01, 0x67 } },
	{ 0x30, 4, 0, { 0x00, 0x01, 0x01, 0x66 } },
	{ 0x31, 4, 0, { 0x00, 0x15, 0x01, 0x52 } },
	{ 0x35, 1, 0, { 0x00 } },
	{ 0x53, 1, 0, { 0x20 } },
	{ 0x12, 0, 0, { 0 } },
};

/* The vendor's idle mode for the always-on face. */
static const struct dcs_step idle_on_46[] = {
	{ 0xfe, 1, 0, { 0x01 } }, { 0xc5, 1, 0, { 0x18 } }, { 0x2a, 1, 0, { 0x02 } },
	{ 0xfe, 1, 0, { 0x00 } }, { 0x35, 1, 0, { 0x02 } }, { 0x51, 1, 0, { 0x64 } },
	{ 0x39, 1, 0, { 0x00 } },
};
static const struct dcs_step idle_off_46[] = {
	{ 0xfe, 1, 0, { 0x01 } }, { 0xc5, 1, 0, { 0x18 } }, { 0x2a, 1, 0, { 0x02 } },
	{ 0xfe, 1, 0, { 0x00 } }, { 0x38, 1, 0, { 0x00 } },
};
static const struct dcs_step idle_on_41[] = {
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x35, 1, 0, { 0x02 } },
	{ 0x39, 1, 0, { 0x00 } },
};
static const struct dcs_step idle_off_41[] = {
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x38, 1, 0, { 0x00 } },
};

/* RM69090 AMOLED in command mode on one lane, TE into the MDP. gpio 110
 * hands its TE and reset lines to the APQ8009W while high, gpio 93
 * switches the 1.8 V supply and gpio 95 the panel's I/O supply from it;
 * the panel keeps its power while the screen is off. The upper button is
 * gpio 90 and the lower one the PMIC's power key. The bootloader's
 * `oem ramoops raw` reads the end of its download buffer in the
 * APQ8026's layout, so each reset copies the log there.
 * Still being brought up, so it stops in fastboot after a crash.
 * The TMA525 is on BLSP1 QUP3 (gpio 29 and 30), its interrupt gpio 98
 * (MPM 38) and reset gpio 31; gpio 94 switches its I/O supply from the
 * 1.8 V one and L11 feeds the bus pull-ups. The 46 mm watch's controller
 * grid is smaller than its panel, as the Apollo3 finds. The AW8624 is on
 * QUP1 (gpio 6 and 7), out of reset while gpio 18 is high. The Apollo3
 * has the motion, heart rate and light sensors and is on BLSP1 QUP4
 * (gpio 12-15, chip select 14) at 16 MHz, with dn_int 99, dn_ack 92,
 * up_int 28 (MPM 17), up_ack 91 and its reset, high for a reset, on
 * gpio 97. Its SWD clock is gpio 19 and its SWD data gpio 17.
 * Bluetooth is the WCNSS, its image on the FAT modem partition and its
 * NV file and address on persist. */
#define BELUGA_AP_COMMON                                                                         \
	.compatible = "oppo,beluga", .firmware_dirs = firmware_dirs, .firmware_part = "vendor",  \
	.pmic_mpm = 62, .crash_to_fastboot = true, .hole_end = HOLE_BELUGA_END,                  \
	.aos_ramoops = { .phys = 0x9fa80000,                                                     \
			 .size = 0x80000,                                                        \
			 .record_size = 0x2000,                                                  \
			 .console_size = 0x40000 },                                              \
	.keys = { { .gpio = 90, .mpm = 30 } }, .usb_phy_init = { 0x73 }, .touch = &touch_tma525, \
	.motor = &motor_aw8624, .battery_driver = &battery_pm660,                                \
	.motor_pins = { .i2c = { .bus = 1, .sda = 6, .scl = 7, .func = 3, .addr = 0x5a },        \
			.enable = 18 },                                                          \
	.hub = &hub_snshub, .light = &light_snshub, .heart_rate = true,                          \
	.bt = { .wcnss = true,                                                                   \
		.wcnss_base = WCNSS_BELUGA_BASE,                                                 \
		.wcnss_end = WCNSS_BELUGA_END,                                                   \
		.wcnss_fw_part = "modem",                                                        \
		.wcnss_fw_path = "/image/wcnss",                                                 \
		.wcnss_nv_part = "persist",                                                      \
		.wcnss_nv_path = "/WCNSS_qcom_wlan_nv.bin",                                      \
		.addr_part = "persist",                                                          \
		.addr_path = "bluetooth/.bt_nv.bin" },                                           \
	.hub_pins = { .spi = 4,                                                                  \
		      .gpio = 12,                                                                \
		      .func = 1,                                                                 \
		      .cs = 14,                                                                  \
		      .reset = 97,                                                               \
		      .dn_int = 99,                                                              \
		      .dn_ack = 92,                                                              \
		      .up_int = 28,                                                              \
		      .up_ack = 91,                                                              \
		      .swdclk = 19,                                                              \
		      .swdio = 17,                                                               \
		      .mpm = 17 }

#define BELUGA_AP_TOUCH                                                                \
	.i2c = { .bus = 3, .sda = 29, .scl = 30, .func = 1, .addr = 0x24 }, .irq = 98, \
	.reset = 31, .mpm = 38, .ldo_io = 11, .ldo_io_uv = 1800000, .power_gpio = 94

const struct board board_beluga_ap = {
	.name = "beluga",
	BELUGA_AP_COMMON,
	.panel = {
		.width = 402, .height = 476, .hz = 60, .te_gpio = 24, .reset_gpio = 25,
		.enable_gpio = { 93, 95, 110 }, .lend_gpio = 110,
		.wake = panel_wake_46, .wake_n = ARRAY_SIZE(panel_wake_46),
		.idle_on = idle_on_46, .idle_on_n = ARRAY_SIZE(idle_on_46),
		.idle_off = idle_off_46, .idle_off_n = ARRAY_SIZE(idle_off_46),
	},
	.touch_pins = { BELUGA_AP_TOUCH, .grid_w = 368, .grid_h = 448 },
	.gauge = { .pm660_cell = &cell_46 },
};

const struct board board_beluga_ap_41 = {
	.name = "beluga41",
	BELUGA_AP_COMMON,
	.panel = {
		.width = 320, .height = 360, .hz = 60, .te_gpio = 24, .reset_gpio = 25,
		.enable_gpio = { 93, 95, 110 }, .lend_gpio = 110,
		.wake = panel_wake_41, .wake_n = ARRAY_SIZE(panel_wake_41),
		.idle_on = idle_on_41, .idle_on_n = ARRAY_SIZE(idle_on_41),
		.idle_off = idle_off_41, .idle_off_n = ARRAY_SIZE(idle_off_41),
	},
	.touch_pins = { BELUGA_AP_TOUCH },
	.gauge = { .pm660_cell = &cell_41 },
};
