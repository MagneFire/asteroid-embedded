/* Huawei Watch 2 (sawfish): APQ8009W with a PM8916. */
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"
#include "soc/max17050.h"
#include "soc/mp2661.h"

/* MP2661 as the vendor's tree sets it, apart from the float voltage,
 * charge current and charge enable, which the driver keeps. */
static const struct board_reg charger_setup[] = {
	{ MP2661_INPUT, 0xff, MP2661_IN_VIN(4600) | MP2661_IN_IIN(455) },
	{ MP2661_POWER_ON, 0x07, MP2661_UVLO(2500) },
	{ MP2661_DISCHG, 0x7f, MP2661_DISCHG_MA(2400) | MP2661_TRICKLE_MA(6) },
	{ MP2661_VREG, 0x03, MP2661_VREG_TRICKLE_3V },
	{ MP2661_TIMER, 0x7e,
	  MP2661_TIMER_TERM | MP2661_TIMER_WDT(0) | MP2661_TIMER_SAFETY | MP2661_TIMER_CC(5) },
	{ MP2661_MISC, 0x6b, MP2661_MISC_NTC | MP2661_MISC_THERMAL(120) },
};

/* The vendor's full MAX17055 model, from apq8009w-pm.dtsi. */
static const struct max17055_model cell_model = {
	.config2 = 0x00d8, .shdn_timer = 0xe000,
	.full_soc_thresh = 0x5a00, .design_cap = 0x034e, .ichgt_term = 0x00a0, .v_empty = 0xa05f, .model_cfg = 0x8400,
	.learn_cfg = 0x4416, .hib_cfg = 0x860b, .convg_cfg = 0x2241,
	.rcomp0 = 0x003a, .tempco = 0x123e, .qrtbl = { 0x1b80, 0x0d80, 0x0680, 0x0580 },
	.qrtbl_n10 = { 0x1880, 0x0000 }, .qrtbl_n20 = { 0x2d80, 0x0000 },
	.cell = {
		0x7d00, 0xb1a0, 0xb850, 0xba40, 0xbbf0, 0xbcc0, 0xbda0, 0xbdc0, 0xbe30, 0xbf00, 0xc0d0, 0xc270,
		0xc8f0, 0xd070, 0xd640, 0xdcb0, 0x0020, 0x04e0, 0x10f0, 0x1430, 0x0020, 0x1040, 0x4000, 0x3e00,
		0x0f00, 0x0f70, 0x0ef0, 0x07c0, 0x0730, 0x06a0, 0x0640, 0x0640, 0x0100, 0x0100, 0x0100, 0x0100,
		0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100,
	},
};

/* Huawei's batt_therm table from qpnp-adc-common.c (100 kOhm pull-up to
 * 1.8 V), every 5 C. */
static const struct board_therm therm[] = {
	{ -250, 1621 }, { -200, 1576 }, { -150, 1523 }, { -100, 1463 }, { -50, 1396 },
	{ 0, 1322 },    { 50, 1242 },   { 100, 1159 },  { 150, 1072 },  { 200, 986 },
	{ 250, 900 },   { 300, 817 },   { 350, 737 },   { 400, 663 },   { 450, 593 },
	{ 500, 529 },   { 550, 471 },   { 600, 418 },   { 650, 371 },   { 700, 329 },
};

/* GPU microcode is in /vendor/firmware/, and the Broadcom Bluetooth patch
 * lives under either murata/ or semco/ on the system partition. */
static const char *const firmware_dirs[] = {
	"/vendor/firmware/",
	"/vendor/firmware/murata/",
	"/vendor/firmware/semco/",
	NULL,
};

/* Automatic brightness levels derived from Huawei's WearOS curve in
 * framework-res.apk (79/255 = 31% at 0 lux up to 100% in bright light),
 * scaled across the 21 setting profiles with an 8% floor. */
/* clang-format off */
static const uint8_t brightness_levels[21][21] = {
	{ 8, 8, 9, 10, 10, 12, 13, 14, 14, 14, 15, 22, 29, 35, 42, 48, 55, 61, 67, 74, 100 },
	{ 9, 10, 10, 11, 12, 13, 15, 16, 16, 16, 17, 24, 30, 36, 42, 48, 54, 60, 66, 72, 100 },
	{ 10, 11, 11, 12, 13, 15, 17, 18, 18, 19, 19, 26, 32, 37, 43, 49, 54, 60, 65, 71, 100 },
	{ 11, 12, 13, 14, 15, 17, 19, 20, 20, 21, 21, 28, 33, 38, 44, 49, 54, 60, 65, 70, 100 },
	{ 13, 13, 14, 15, 16, 18, 21, 22, 22, 23, 23, 29, 34, 40, 44, 49, 54, 59, 64, 69, 100 },
	{ 14, 14, 15, 16, 18, 20, 23, 23, 24, 25, 25, 31, 36, 41, 45, 50, 55, 59, 64, 68, 100 },
	{ 15, 15, 16, 18, 19, 22, 25, 25, 26, 27, 28, 33, 38, 42, 46, 51, 55, 59, 63, 68, 100 },
	{ 16, 17, 18, 19, 21, 23, 27, 27, 28, 29, 30, 35, 39, 43, 47, 51, 55, 59, 63, 67, 100 },
	{ 17, 18, 19, 20, 22, 25, 29, 29, 30, 31, 32, 37, 41, 45, 48, 52, 56, 60, 63, 67, 100 },
	{ 18, 19, 20, 22, 23, 27, 31, 31, 32, 33, 34, 39, 42, 46, 49, 53, 56, 60, 64, 67, 100 },
	{ 20, 20, 21, 23, 25, 28, 33, 33, 34, 35, 36, 41, 44, 47, 51, 54, 57, 61, 64, 68, 100 },
	{ 21, 21, 22, 25, 26, 30, 35, 35, 36, 37, 38, 43, 46, 49, 52, 55, 58, 61, 65, 68, 100 },
	{ 22, 23, 24, 26, 28, 32, 36, 37, 38, 39, 40, 45, 48, 50, 53, 56, 59, 62, 66, 69, 100 },
	{ 23, 24, 25, 27, 29, 33, 38, 39, 40, 41, 42, 47, 49, 52, 55, 57, 60, 63, 67, 70, 100 },
	{ 24, 25, 26, 29, 31, 35, 40, 41, 42, 43, 45, 49, 51, 54, 56, 59, 62, 65, 68, 71, 100 },
	{ 25, 26, 27, 30, 32, 37, 42, 43, 44, 45, 47, 51, 53, 55, 58, 60, 63, 66, 69, 72, 100 },
	{ 26, 27, 29, 31, 34, 38, 44, 45, 46, 47, 49, 53, 55, 57, 59, 62, 64, 67, 70, 74, 100 },
	{ 28, 29, 30, 33, 35, 40, 46, 47, 48, 49, 51, 55, 57, 59, 61, 63, 66, 69, 72, 76, 100 },
	{ 29, 30, 31, 34, 37, 42, 48, 49, 50, 51, 53, 57, 59, 61, 63, 65, 68, 71, 74, 78, 100 },
	{ 30, 31, 32, 35, 38, 43, 50, 51, 52, 53, 55, 59, 61, 63, 65, 67, 70, 73, 76, 80, 100 },
	{ 31, 32, 34, 37, 40, 45, 52, 53, 54, 55, 57, 61, 63, 65, 67, 69, 71, 75, 78, 82, 100 },
};
/* clang-format on */

/* Brightness control on with dimming off, as both panel trees send it. */
static const struct dcs_step panel_wake[] = { { 0x53, 1, 0, { 0x20 } } };

/* Ambient idle mode: both AUO W022 and EDO RM67162 select page 0, wait
 * 150 ms after a NOP, then enter idle mode (0x39). */
static const struct dcs_step idle_on[] = {
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x00, 1, 150, { 0x00 } },
	{ 0x39, 0, 0, { 0 } },
};
static const struct dcs_step idle_off[] = {
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x38, 0, 0, { 0 } },
};

const struct board board_sawfish = {
	.name = "sawfish",
	.compatible = "huawei,sawfish",
	.heart_rate = true,
	/* AUO W022 or EDO RM67162, 390x390 command-mode AMOLED on one lane,
	 * TE into the MDP on gpio 24, reset on gpio 25. */
	.panel = {
		.width = 390, .height = 390,
		.refresh_hz = 60, .te_gpio = 24, .round = true, .reset_gpio = 25,
		.brightness_levels = brightness_levels,
		.lp_commands = true,
		.wake = panel_wake, .wake_n = sizeof panel_wake / sizeof panel_wake[0],
		.idle_on = idle_on, .idle_on_n = sizeof idle_on / sizeof idle_on[0],
		.idle_off = idle_off, .idle_off_n = sizeof idle_off / sizeof idle_off[0],
	},
	.firmware_dirs = firmware_dirs,
	/* BCM43430A1 on BLSP1 UART2 (gpio 20, 21 function 3; 111, 112
	 * function 2). Both wake lines are active low; L9 feeds it at 3.1 V. */
	.bt = {
		.uart = 2, .gpio = 20, .func = 3, .dev_wake = 38, .host_wake = 47, .reg_on = 52, .mpm = 50,
		.dev_wake_active = false, .host_wake_active = false, .ldo = 9, .ldo_uv = 3100000,
		.addr_part = "nvdata", .addr_path = "MACBT", .patch = "BCM43430A1.hcd",
		.sleep_mode = { 1, 0x18, 0x18, 0, 0, 1, 1, 0, 0, 0, 0, 0 },
	},
	.pmic_mpm = 62,
	.key_reset_ms = 10256,
	.crash_to_fastboot = true,
	/* Lower hardware button on gpio 96 (MPM 36), active low. */
	.keys = { { .gpio = 96, .mpm = 36 } },
	.usb_phy_init = { 0x73 },
	/* Keep Wi-Fi REG_ON (gpio 39) low. */
	.gpios_low = { 39 },
	/* Cypress CS445A (CYTTSP5) on BLSP1 QUP3, 390x390 grid matching the
	 * panel, VDD on L10 (2.8 V) and VIO on L5 (1.8 V). */
	.touch = &touch_tma525,
	.touch_pins = { .i2c = { .bus = 3, .sda = 29, .scl = 30, .func = 1, .addr = 0x1c }, .irq = 94, .reset = 95,
			.mpm = 34, .ldo = 10, .ldo_uv = 2800000, .ldo_io = 5, .ldo_io_uv = 1800000,
			.x_first = true },
	/* Huawei STM32 sensor hub on BLSP1 QUP4 SPI (gpio 12, 13, 15,
	 * function 1), with sync and wake lines. */
	.hub = &hub_xpro,
	.hub_pins = { .spi = 4, .gpio = 12, .func = 1, .wake_mcu = 49, .mcu_wake = 50, .mpm = 9,
		      .read_sync = 36, .write_sync = 14, .reset = 99, .boot0 = 41, .sensor_power = 98,
		      .ap_status = 26, .gesture = 31, .gesture_mpm = 19 },
	.light = &light_xpro,
	/* PM8916 QPNP vibrator at 3.1 V. */
	.motor = &motor_pm8226,
	.motor_pins = { .vib_mv = 3100 },
	/* MP2661 switching charger and MAX17055 fuel gauge on BLSP1 QUP5,
	 * charger IRQ on gpio 58 (MPM 8); thermistor on PM8916 VADC MPP2. */
	.battery_driver = &battery_mp2661,
	.charger = { .i2c = { .bus = 5, .sda = 18, .scl = 19, .func = 2, .addr = 0x09 }, .irq = 58, .mpm = 8,
		     .setup = charger_setup, .setup_n = sizeof charger_setup / sizeof charger_setup[0],
		     .cell_mah = 420, .pmic_charger_off = true },
	.fuel_gauge = &gauge_max17050,
	.gauge = { .i2c = { .bus = 5, .sda = 18, .scl = 19, .func = 2, .addr = 0x36 },
		   .model_17055 = &cell_model, .host_temp = true },
	.rsense_uohm = 10000,
	.therm = therm,
	.therm_n = sizeof therm / sizeof therm[0],
	.therm_adc = { .chan = 0x11, .mpp = 2, .route = 1, .settle = 0xb },
};
