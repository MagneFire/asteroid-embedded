/* Fossil Gen 6 (hoki): SDA429W with a PM660. */
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"
#include "soc/qcom/pm660_charge.h"

static const char *const firmware_dirs[] = { "/firmware/", NULL };

/* The gauge profile of the vendor's tree (4917649_300mah); the rest is zeros. */
static const uint8_t profile[PM660_PROFILE_LEN] = {
	0xa2, 0x20, 0x80, 0x04, 0x47, 0x0b, 0x88, 0x05, 0xd8, 0x1c, 0xad, 0x01, 0x1f, 0x05, 0x42,
	0x03, 0x88, 0x18, 0x2d, 0x22, 0x54, 0x3d, 0x45, 0x4a, 0x8c, 0x00, 0x00, 0x00, 0x19, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x71, 0xb5, 0x64, 0xc4, 0x27, 0xc3, 0x1f, 0x00, 0x08, 0x00, 0x7c,
	0xc2, 0x5a, 0xe4, 0x09, 0xfd, 0x37, 0xf3, 0xcd, 0x04, 0xf3, 0xfa, 0x62, 0xd5, 0xc8, 0x12,
	0x3f, 0x06, 0x09, 0x20, 0x27, 0x00, 0x14, 0x00, 0xc2, 0x21, 0xb3, 0x0d, 0x0a, 0x12, 0xc6,
	0x04, 0xde, 0x1c, 0x2d, 0x02, 0xcf, 0x0d, 0x40, 0x0a, 0xbd, 0x18, 0x71, 0x22, 0x8a, 0x3c,
	0x6a, 0x4b, 0x8a, 0x00, 0x00, 0x00, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0xd8, 0xc2, 0x97,
	0xd5, 0xc7, 0xcb, 0x19, 0x00, 0x00, 0x00, 0x93, 0xeb, 0x5a, 0xe4, 0x02, 0xf4, 0x74, 0xea,
	0x11, 0xd4, 0x86, 0x03, 0x2d, 0xf3, 0x35, 0x13, 0x99, 0x33, 0xcc, 0xff, 0x07, 0x10, 0x00,
	0x00, 0x2b, 0x01, 0x33, 0x47, 0x19, 0x00, 0x40, 0x00, 0x64, 0x07, 0x0a, 0xfa, 0xff,
};

/* The vendor's, without its step at 21 C, which changes nothing. It
 * restarts a finished charge at 98% instead of at a voltage, so the
 * recharge voltages are ours, 100 mV below the float voltage. */
static const struct pm660_policy policy = {
	.zone_count = 4,
	.zone_top = { 20, 160, 460, 580 },
	.float_mv = { 4450, 4450, 4450, 4200 },
	.recharge_mv = { 4350, 4350, 4350, 4100 },
	.computer_ma = 350,
	.float_charger_ma = 500,
	.unknown_ma = 500,
};

/* The empty voltage and the system termination current are the defaults of
 * the vendor's gauge driver, as its tree has neither. The vendor charges
 * at up to 600 mA from a wall charger, by timers and a temperature taken
 * once; here it is never more than the tree's 300 mA. */
static const struct pm660_cell cell = {
	.name = "300 mAh",
	.policy = &policy,
	.mah = 300,
	.fcc_max_ma = 300,
	.icl_ma = 800,
	.zone_ma = { 0, 150, 300, 300 },
	.therm_coeffs = { 0xd2, 0x50, 0xff },
	.profile = profile,
	.cutoff_mv = 3200,
	.empty_mv = 2850,
	.float_mv = 4450,
	.cc_cv_mv = 4440,
	.sys_term_ma = -125,
	.cutoff_ma = 40,
	.chg_term_ma = 25,
	.sync_sleep_ma = 30,
};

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
	/* WCN3988 on BLSP2 UART2 (gpio 20-23), woken by its RX line. */
	.bt = { .driver = &bt_qca, .uart = 6, .gpio = 20, .func = 2, .reg_on = 47, .core_on = 57,
		.mpm = 13, .smps = 5, .smps_uv = 1352000, .fw_part = "bluetooth",
		.patch = "image/apbtfw11.tlv", .nvm = "image/apnv11.bin",
		.addr_part = "persist", .addr_path = "btmac.ini" },
	.touch = &touch_raydium,
	.touch_pins = { .i2c = { .bus = 4, .sda = 14, .scl = 15, .func = 3, .addr = 0x39 }, .range = 416,
			.irq = 65, .reset = 64, .mpm = 27 },
	.motor = &motor_pm660_erm,
	.motor_pins = { .vib_mv = 3200 },
	.battery_driver = &battery_pm660,
	.gauge = { .pm660_cell = &cell },
	.hub = &hub_bg,
	.hub_pins = { .irq = 43, .mpm = 22 },
	.light = &light_bg,
	.crown = &crown_bg,
};
