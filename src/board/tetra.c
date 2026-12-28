/* Sony SmartWatch 3 (tetra), a BCM23550 watch. */
#include "asteroid.h"
#include "board/board.h"
#include "storage/sony_ta.h"

/* The pads of the lines this table names, as the vendor's dt-blob has
 * them for its kernel. Two differ: BSC2's get the slew control that
 * u-boot sets, and the light sensor's reset has no pull-down against its
 * high level. GPIO 24 stays a GPIO: as PWM2 it would toggle the
 * backlight chip's enable. */
static const struct board_pad pads[] = {
	{ 0x028, 0x440 }, /* gpio 111: sensor hub interrupt */
	{ 0x044, 0x003 }, /* gpio 2: panel reset */
	{ 0x048, 0x003 }, /* gpio 3: Wi-Fi reset */
	{ 0x064, 0x003 }, /* gpio 10: light sensor reset */
	{ 0x07c, 0x130 }, /* BSC2 clock: backlight and light sensor */
	{ 0x080, 0x130 }, /* BSC2 data */
	{ 0x084, 0x223 }, /* UARTB2 TX: Bluetooth */
	{ 0x088, 0x223 }, /* UARTB2 RX */
	{ 0x08c, 0x223 }, /* UARTB2 RTS */
	{ 0x090, 0x223 }, /* UARTB2 CTS */
	{ 0x094, 0x020 }, /* gpio 22: battery variant */
	{ 0x098, 0x003 }, /* gpio 23: GPS regulator */
	{ 0x09c, 0x003 }, /* gpio 24: backlight enable */
	{ 0x0a0, 0x003 }, /* gpio 25: NFC wake */
	{ 0x0ac, 0x003 }, /* gpio 28: Bluetooth REG_ON */
	{ 0x0b0, 0x003 }, /* gpio 32: Bluetooth BT_WAKE */
	{ 0x0c0, 0x403 }, /* gpio 100: NFC enable */
	{ 0x0d8, 0x000 }, /* BSC4 clock: touch */
	{ 0x0dc, 0x003 }, /* BSC3 clock: sensor hub */
	{ 0x0e0, 0x003 }, /* BSC3 data */
	{ 0x0e4, 0x000 }, /* BSC4 data */
	{ 0x154, 0x420 }, /* gpio 73: touch interrupt */
	{ 0x158, 0x420 }, /* gpio 72: Bluetooth HOST_WAKE */
	{ 0x160, 0x403 }, /* gpio 70: touch reset */
	{ 0, 0 },
};

/* On the system partition. */
static const char *const firmware_dirs[] = { "/vendor/firmware/", "/etc/firmware/", "/etc/", NULL };

const struct board board_tetra = {
	.name = "tetra",
	.compatible = "bcm,java",
	.pads = pads,
	/* NT35310 320x320 transflective LCD on one DSI lane, reset on gpio 2. */
	.panel = {
		.width = 320, .height = 320,
		.lines = 320, .refresh_hz = 60, .round = false, .lcd = true,
		.reset_gpio = 2,
	},
	.firmware_dirs = firmware_dirs,
	/* BCM43341 on UARTB2, REG_ON on gpio 28. Both wake lines are active
	 * low. Sleep mode: UART, host idle threshold 2, controller 2, both
	 * polarities 0, then the SCO/LPM/tristate flags. */
	.bt = {
		.uart = 1, .reg_on = 28, .dev_wake = 32, .host_wake = 72, .mpm = 72,
		.dev_wake_active = false, .host_wake_active = false,
		.patch = "BCM43341B0_002.001.014.0122.0181.hcd",
		.addr_read = sony_ta_read_bt_addr,
		.sleep_mode = { 1, 2, 2, 0, 0, 1, 1, 0, 0, 0, 0, 0 },
	},
	/* The GPS regulator and the NFC chip's wake and enable (Wi-Fi reset
	 * gpio 3 is driven low by wifi_off; gpio 22 is an input that tells
	 * the battery). */
	.gpios_low = { 23, 25, 100 },
	.crash_to_fastboot = true,
	.battery_driver = &battery_bcmpmu,
	/* Synaptics S2202 (RMI4 F11) on BSC4, interrupt on gpio 73, reset on
	 * gpio 70, with the vendor's waits. */
	.touch = &touch_rmi4,
	.touch_pins = {
		.i2c = { .bus = 3, .addr = 0x20 }, .irq = 73, .reset = 70, .mpm = 73,
		.f11_ctrl58 = 0x62, .f11_palm_size = 60,
		.power_delay_ms = 160, .reset_active_ms = 20, .reset_delay_ms = 100,
		.irq_edge = true, .f11_wake_gesture = true,
	},
	/* PNI EM7180 on BSC3, interrupt on gpio 111, supply on GPLDO1. */
	.hub = &hub_em7180,
	.hub_pins = { .i2c = { .bus = 2, .addr = 0x28 }, .irq = 111, .mpm = 111, .ldo = PMU_REG_GP1 },
	/* TI LM3630A on BSC2, enable on gpio 24. */
	.backlight = &backlight_lm3630a,
	.backlight_pins = { .i2c = { .bus = 1, .addr = 0x36 }, .enable = 24 },
	/* ROHM BH1721FVC on BSC2, reset on gpio 10. */
	.light = &light_bh1721,
	.light_pins = { .i2c = { .bus = 1, .addr = 0x23 }, .reset_gpio = 10 },
	/* The vibrator on the audio block. */
	.motor = &motor_audioh,
};
