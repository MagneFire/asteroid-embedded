/* Fossil Gen 4 (firefish): ray's board with a larger panel and cell. */
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"
#include "sensors/auto_brightness.h"
#include "soc/stc3117.h"

static const struct stc3117_cell cell = {
	.cnom_mah = 330,
	.rsense_mohm = 10,
	.rint_mohm = 529,
	.cc_cnf = 66,
	.vm_cnf = 177,
	.alm_soc = 15,
	.alm_mv = 3600,
	.relax_ma = 15,
	.derating = { 0, 0, 0, 15, 15, 61, 273 },
	.ocv_mv = { 3300, 3563, 3675, 3688, 3705, 3733, 3750, 3770, 3803, 3841, 3907, 3951, 3991,
		    4107, 4203, 4319 },
	.soc = { 0x00, 0x06, 0x0c, 0x14, 0x1e, 0x28, 0x32, 0x3c, 0x50, 0x64, 0x78, 0x82, 0x8c, 0xa0,
		 0xb4, 0xc8 },
};

/* clang-format off */
static const struct dcs_step panel_wake[] = {
	{ 0xfe, 1, 0, { 0x01 } }, { 0x0a, 1, 0, { 0xf0 } }, { 0xfe, 1, 0, { 0x0a } },
	{ 0x29, 1, 0, { 0x92 } }, { 0xfe, 1, 0, { 0x00 } },
	{ 0x2a, 4, 0, { 0x00, 0x0a, 0x01, 0xcf } }, { 0x2b, 4, 0, { 0x00, 0x00, 0x01, 0xc5 } },
	{ 0x30, 4, 0, { 0x00, 0x00, 0x01, 0xc5 } }, { 0x31, 4, 0, { 0x00, 0x0a, 0x01, 0xcf } },
	{ 0x12, 0, 0, { 0 } }, { 0x35, 1, 0, { 0x00 } }, { 0x53, 1, 0, { 0x20 } },
	{ 0xfe, 1, 0, { 0x07 } }, { 0x00, 1, 0, { 0x30 } }, { 0xfe, 1, 0, { 0x00 } },
};
/* clang-format on */
static const struct dcs_step idle_on[] = { { 0x39, 0, 31, { 0 } } };
static const struct dcs_step idle_off[] = { { 0x38, 0, 31, { 0 } } };
static const struct lux_hysteresis hysteresis = {
	.lux = { 25, 50, 100, 200, 400, 500, 800, 1000, 1600, 5000, 10000 },
	.brighten = { 4173, 2130, 979, 489, 251, 200, 125, 99, 60, 19, 9, 6 },
	.darken = { 806, 680, 494, 328, 201, 167, 111, 90, 57, 18, 9, 6 },
	.brighten_ms = 1500,
	.darken_ms = 10000,
};
static const char *const firmware_dirs[] = { "/firmware/", NULL };

const struct board board_firefish = {
	.name = "firefish",
	.compatible = "fossil,firefish",
	.smem_subtype = 5,
	/* AUO H139, 454x454 AMOLED in command mode on one lane. */
	.panel = {
		.width = 454, .height = 454,
		.refresh_hz = 45, .te_gpio = 24, .round = true, .reset_gpio = 25,
		.wake = panel_wake, .wake_n = sizeof panel_wake / sizeof panel_wake[0],
		.idle_on = idle_on, .idle_on_n = 1, .idle_off = idle_off, .idle_off_n = 1,
		.io_ldo = 6, .io_uv = 1800000,
		.brightness_levels = fossil_brightness_levels,
		.brightness_hysteresis = &hysteresis,
		.aod_auto_pct = 60,
	},
	.brightness_init = 50,
	.firmware_dirs = firmware_dirs,
	.firmware_part = "vendor",
	.bt = { .wcnss = true, .wcnss_fw_part = "modem", .wcnss_fw_path = "/image/wcnss",
		.wcnss_nv_part = "persist", .wcnss_nv_path = "/WCNSS_qcom_wlan_nv.bin",
		.addr_part = "persist", .addr_path = "/bluetooth/.bt_nv.bin" },
	.pmic_mpm = 62,
	.key_reset_ms = 10256,
	.crash_to_fastboot = true,
	.keys = { { .gpio = 90, .mpm = 30 }, { .gpio = 91, .mpm = 32 } },
	.usb_phy_init = { 0x73, 0x3d, 0x7f },
	.touch = &touch_raydium,
	.touch_pins = { .i2c = { .bus = 5, .sda = 18, .scl = 19, .func = 2, .addr = 0x39 }, .range = 454,
			.irq = 13, .reset = 12, .mpm = 10, .ldo = 16, .ldo_uv = 1800000 },
	.hub = &hub_lsm6ds3,
	.hub_pins = { .spi = 6, .gpio = 8, .func = 1, .cs = 10, .irq = 96, .mpm = 36, .axes = { -2, -1, -3 } },
	.light = &light_ltr308,
	.light_pins = { .i2c = { .bus = 1, .sda = 6, .scl = 7, .func = 3, .addr = 0x53 },
			.cal_part = "persist", .cal_path = "/sensors/sns.reg", .cal_off = 0x100, .cal_default = 100 },
	.battery_driver = &battery_smb231,
	.charger = { .i2c = { .bus = 4, .sda = 14, .scl = 15, .func = 2, .addr = 0x12 }, .irq = 49, .mpm = 11,
		     .setup = fossil_charger_setup,
		     .setup_n = sizeof fossil_charger_setup / sizeof fossil_charger_setup[0],
		     .irqs_awake = 0xbb, .irqs_asleep = 0x21, .cmd1 = 1, .cell_mah = 330,
		     .pmic_charger_off = true, .cable_from_pmic = true },
	.fuel_gauge = &gauge_stc3117,
	.gauge = { .i2c = { .bus = 4, .sda = 14, .scl = 15, .func = 2, .addr = STC3117_ADDR }, .cell = &cell },
	.motor = &motor_pm8226,
	.motor_pins = { .vib_mv = 3100 },
	.heart_rate = true,
	.hr_pins = { .addr = 0x15, .irq = 110, .touch = 95, .touch_mpm = 35 },
	.wear = &wear_pah8011,
	/* Its motion line, gpio 27, is no MPM pin. */
	.crown = &crown_pat9126,
	.crown_pins = { .i2c = { .bus = 5, .sda = 18, .scl = 19, .func = 2, .addr = 0x75 }, .irq = 27,
			.vdd_ldo = 14, .vddio_ldo = 16, .vld_ldo = 18,
			.vdd_uv = 1800000, .vddio_uv = 1800000, .vld_uv = 2850000 },
};
