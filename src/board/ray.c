/* Skagen Falster 2 (ray): APQ8009W with a PM8916. */
#include "asteroid.h"
#include "display/display.h"
#include "soc/stc3117.h"

/* The vendor's SMB231 setup: 500 mA in, 300 mA charge, 4.36 V, limits 0/56 C hard, 17/45 C soft. */
const struct board_reg fossil_charger_setup[9] = {
	{ 0x00, 7 << 2, 2 << 2 },
	{ 0x01, 3 << 6, 0 },
	{ 0x02, 1 << 6 | 7, 1 << 6 | 2 },
	{ 0x03, 0xff, 0 << 5 | (4360 - 3480) / 40 },
	{ 0x04, 1 << 5 | 3, 2 },
	{ 0x05, 0xfd, 3 << 4 | 2 << 2 },
	{ 0x06, 3 << 4, 2 << 4 },
	{ 0x07, 0xe8, 0x08 },
	{ 0x08, 0, 2 << 6 },
};

static const struct stc3117_cell cell = {
	.cnom_mah = 300,
	.rsense_mohm = 10,
	.rint_mohm = 592,
	.cc_cnf = 59,
	.vm_cnf = 177,
	.alm_soc = 15,
	.alm_mv = 3600,
	.relax_ma = 15,
	.derating = { 0, 0, 0, 16, 16, 67, 338 },
	.ocv_mv = { 3300, 3560, 3674, 3687, 3704, 3732, 3749, 3769, 3803, 3841, 3905, 3950, 3992,
		    4106, 4203, 4317 },
	.soc = { 0x00, 0x06, 0x0c, 0x14, 0x1e, 0x28, 0x32, 0x3c, 0x50, 0x64, 0x78, 0x82, 0x8c, 0xa0,
		 0xb4, 0xc8 },
};

/* clang-format off */
static const struct dcs_step panel_wake[] = {
	{ 0xfe, 1, 0, { 0x01 } }, { 0x0a, 1, 0, { 0xf0 } }, { 0xfe, 1, 0, { 0x0a } },
	{ 0x29, 1, 0, { 0x92 } }, { 0xfe, 1, 0, { 0x00 } },
	{ 0x2a, 4, 0, { 0x00, 0x02, 0x01, 0x87 } }, { 0x2b, 4, 0, { 0x00, 0x00, 0x01, 0x85 } },
	{ 0x30, 4, 0, { 0x00, 0x00, 0x01, 0x85 } }, { 0x31, 4, 0, { 0x00, 0x02, 0x01, 0x87 } },
	{ 0x12, 0, 0, { 0 } }, { 0x35, 1, 0, { 0x00 } }, { 0x53, 1, 0, { 0x20 } },
};
/* clang-format on */
static const struct dcs_step idle_on[] = { { 0x39, 0, 31, { 0 } } };
static const struct dcs_step idle_off[] = { { 0x38, 0, 31, { 0 } } };
static const char *const firmware_dirs[] = { "/firmware/", NULL };

const struct board board_ray = {
	.name = "ray",
	.compatible = "fossil,ray",
	.smem_subtype = 5,
	/* AUO X120, 390x390 AMOLED in command mode on one lane. */
	.panel = {
		.width = 390, .height = 390,
		.hz = 45, .te_gpio = 24, .round = true, .reset_gpio = 25,
		.wake = panel_wake, .wake_n = sizeof panel_wake / sizeof panel_wake[0],
		.idle_on = idle_on, .idle_on_n = 1, .idle_off = idle_off, .idle_off_n = 1,
		.io_ldo = 6, .io_uv = 1800000,
	},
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
	.touch_pins = { .i2c = { .bus = 5, .sda = 18, .scl = 19, .func = 2, .addr = 0x39 }, .range = 390,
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
		     .irqs_awake = 0xbb, .irqs_asleep = 0x21, .cmd1 = 1, .cell_mah = 300,
		     .pmic_charger_off = true, .cable_from_pmic = true },
	.fuel_gauge = &gauge_stc3117,
	.gauge = { .i2c = { .bus = 4, .sda = 14, .scl = 15, .func = 2, .addr = STC3117_ADDR }, .cell = &cell },
	.motor = &motor_pm8226,
	.motor_pins = { .vib_mv = 3100 },
	/* PAH8011 on the LTR-308's bus, its INT1 on gpio 110. */
	.heart_rate = true,
	.hr_pins = { .addr = 0x15, .irq = 110 },
	/* PAT9126 on the touch bus; its motion line, gpio 27, is no MPM pin. */
	.crown = &crown_pat9126,
	.crown_pins = { .i2c = { .bus = 5, .sda = 18, .scl = 19, .func = 2, .addr = 0x75 }, .irq = 27,
			.vdd_ldo = 14, .vddio_ldo = 16, .vld_ldo = 18,
			.vdd_uv = 1800000, .vddio_uv = 1800000, .vld_uv = 2850000 },
};
