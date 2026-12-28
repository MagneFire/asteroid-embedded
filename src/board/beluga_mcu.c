/* OPPO Watch (beluga), run by its Apollo3 Blue microcontroller with the
 * application processor off. Two sizes: the 46 mm watch with a 402x476
 * panel and the 41 mm one with a 320x360 panel, otherwise wired the
 * same but for one enable line. Pins are the Apollo3's pad numbers. */
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"
#include "sensors/tsl258x.h"

/* The panel's SPI master, IOM5: MOSI, SCK, MISO, and its chip select 3
 * on pad 45. Pads 4 and 14 go high, as the vendor's firmware has them
 * from its start on; what they switch is not known. Without pad 36
 * high the touch controller and the haptics driver do not answer on
 * IOM0. GNSS (pads 41 and 17) and heart rate (pad 31, and pad 19 as
 * an input) stay off. */
static const struct board_mcu_pad pads[] = {
	{ 4, PAD_FUNC_GPIO, PAD_OUT_HIGH },
	{ 14, PAD_FUNC_GPIO, PAD_OUT_HIGH },
	{ 36, PAD_FUNC_GPIO, PAD_OUT_HIGH },
	{ 17, PAD_FUNC_GPIO, PAD_OUT_LOW },
	{ 31, PAD_FUNC_GPIO, PAD_OUT_LOW },
	{ 19, PAD_FUNC_GPIO, PAD_INPUT },
	{ 41, PAD_FUNC_GPIO, PAD_OUT_LOW },
	{ 47, 5, PAD_STRONG },
	/* An SPI master's clock pad needs its input on: the IOM reads the
	 * clock back to sample, and without it reads stall and give zeros. */
	{ 48, 5, PAD_INPUT | PAD_STRONG },
	{ 49, 5, PAD_INPUT },
	{ 45, 1, PAD_NCE(2) },
	{ 0, 0xff, 0 },
};

/* The AFE4900's SPI on IOM2, set only while it is on: MISO, SCK, MOSI
 * and its chip select 3 on pad 34. */
/* clang-format off */
static const struct board_mcu_pad hr_pads[] = {
	{ 25, 5, PAD_INPUT },
	{ 27, 5, PAD_INPUT | PAD_STRONG },
	{ 28, 5, PAD_STRONG },
	{ 34, 1, PAD_NCE(2) },
	{ 0, 0xff, 0 },
};
/* clang-format on */

/* On IOM0 with the touch controller, left running by the vendor's
 * firmware: the TSL258x light sensor's power bit and the LPS22HH
 * barometer's data rate and one-shot are cleared, and the AK09918
 * magnetometer is powered down. The SX932x is the wear sensor's. */
/* clang-format off */
static const struct board_chip_off chips_off[] = {
	{ 0x0c, 0x31, 0xff, 0x00, 0, 0xff },
	{ 0x29, 0x80, 0x01, 0, 0, 0xff },
	{ 0x5c, 0x10, 0x70, 0, 0, 0xff },
	{ 0x5c, 0x11, 0x03, 0, 0, 0xff },
	{ 0 },
};
/* clang-format on */

/* From reset to the picture on: the user command page, the partial area
 * over the visible part of the panel's memory, tearing on, brightness
 * control on, out of sleep. Windows and the pixel format are the
 * driver's. */
static const struct dcs_step panel_on_46[] = {
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x31, 4, 0, { 0x00, 0x28, 0x01, 0xb9 } },
	{ 0x30, 4, 0, { 0x00, 0x00, 0x01, 0xdb } },
	{ 0x12, 0, 0, { 0 } },
	{ 0x35, 1, 0, { 0x00 } },
	{ 0x53, 1, 0, { 0x20 } },
	{ 0x11, 0, 64, { 0 } },
	{ 0x29, 0, 0, { 0 } },
	{ 0xc4, 1, 0, { 0x80 } },
	{ 0x80, 1, 0, { 0x4f } },
};

static const struct dcs_step panel_on_41[] = {
	{ 0xfe, 1, 0, { 0x05 } },
	{ 0xa3, 1, 0, { 0x80 } },
	{ 0xfe, 1, 0, { 0x00 } },
	{ 0x35, 1, 0, { 0x00 } },
	{ 0x53, 1, 0, { 0x20 } },
	{ 0x30, 4, 0, { 0x00, 0x00, 0x01, 0x67 } },
	{ 0x31, 4, 0, { 0x00, 0x14, 0x01, 0x53 } },
	{ 0x12, 0, 0, { 0 } },
	{ 0x11, 0, 85, { 0 } },
	{ 0x29, 0, 0, { 0 } },
	{ 0xc4, 1, 0, { 0x80 } },
	{ 0x80, 1, 0, { 0x4f } },
};

/* RM69090 AMOLED on IOM5 at 48 MHz, mode 3: data/command on pad 46,
 * reset on pad 10, tearing on pad 11. The touch controller, the
 * haptics driver, the light sensor and the SX932x wear sensor share
 * IOM0's I2C (SCL pad 5, SDA pad 6). The battery is
 * on ADC channel 7 (pad 35) behind a divider that makes the 2.0 V
 * reference 7.2 V. Keys on pads 15 (upper, power) and 38; 38 is also
 * the PMIC's power key and 15 the AP's fastboot key, so neither is ever
 * driven. The LSM6DSO accelerometer is alone on IOM3's I2C (SCL pad 42,
 * SDA pad 43), its INT1 on pad 13. The AFE4900 heart rate front end is
 * on IOM2 at 4 MHz, mode 0: supply pad 31, reset 19, ADC_RDY 18. The application processor's link is the IO slave
 * on pads 0-3 with request and acknowledge lines: up to the AP on 29 and
 * 33, down from it on 30 and 32. Brightness starts at mce's default of
 * 60 per cent: at 100 the automatic brightness is too bright indoors. */
#define BELUGA_MCU_COMMON                                                                 \
	.mcu_pads = pads, .heart_rate = true,                                             \
	.chips_off = { { .bus = 0, .sda = 6, .scl = 5, .func = 0 }, chips_off },          \
	.battery_driver = &battery_adc,                                                   \
	.battery_adc = { .pad = 35, .func = 0, .channel = 7, .mv_full = 7200 },           \
	.key_gpio = { 15, 38 }, .input_only = { 15, 38 }, .touch = &touch_tma525,         \
	.hub = &hub_lsm6dso,                                                              \
	.hub_pins = { .i2c = { .bus = 3, .sda = 43, .scl = 42, .func = 4, .addr = 0x6a }, \
		      .irq = 13 },                                                        \
	.hr_pins = { .pads = hr_pads,                                                     \
		     .spi_bus = 2,                                                        \
		     .spi_cs = 3,                                                         \
		     .spi_hz = 4000000,                                                   \
		     .power = 31,                                                         \
		     .reset = 19,                                                         \
		     .irq = 18 },                                                         \
	.motor = &motor_aw8624,                                                           \
	.motor_pins = { .i2c = { .bus = 0, .sda = 6, .scl = 5, .func = 0, .addr = 0x5a }, \
			.enable = 26 },                                                   \
	.light = &light_tsl258x, .brightness_init = 60, .wear = &wear_sx932x,             \
	.wear_i2c = { .bus = 0, .sda = 6, .scl = 5, .func = 0, .addr = 0x28 },            \
	.ap_link = { .up_int = 29,                                                        \
		     .up_ack = 33,                                                        \
		     .dn_int = 30,                                                        \
		     .dn_ack = 32,                                                        \
		     .own_gpio = 36,                                                      \
		     .release_gpio = 14 },                                                \
	.ble_gpio = 4

const struct board board_beluga_mcu = {
	.name = "beluga",
	.compatible = "oppo,beluga",
	BELUGA_MCU_COMMON,
	.panel = {
		.width = 402, .height = 476, .refresh_hz = 60, .te_gpio = 11, .reset_gpio = 10,
		.power_on_steps = panel_on_46, .on_n = ARRAY_SIZE(panel_on_46),
		.spi_bus = 5, .spi_cs = 3, .spi_mode = 3, .spi_hz = 48000000, .dc_gpio = 46, .enable_gpio = { 7, 12 },
		.spi_pads = { 45, 47, 48, 49 },
		.col_offset = 40, .id = { 0x09, 0x80, 0x01 },
	},
	.light_pins = { .i2c = { .bus = 0, .sda = 6, .scl = 5, .func = 0, .addr = 0x29 }, .profile = &tsl258x_46mm },
	.touch_pins = { .i2c = { .bus = 0, .sda = 6, .scl = 5, .func = 0, .addr = 0x24 }, .irq = 23, .reset = 22,
			.grid_w = 368, .grid_h = 448 },
};

/* The 41 mm watch: pad 12 switches the touch controller instead of the
 * panel. */
const struct board board_beluga_mcu_41 = {
	.name = "beluga",
	.compatible = "oppo,beluga",
	BELUGA_MCU_COMMON,
	.panel = {
		.width = 320, .height = 360, .refresh_hz = 60, .te_gpio = 11, .reset_gpio = 10,
		.power_on_steps = panel_on_41, .on_n = ARRAY_SIZE(panel_on_41),
		.spi_bus = 5, .spi_cs = 3, .spi_mode = 3, .spi_hz = 48000000, .dc_gpio = 46, .enable_gpio = { 7, 0 },
		.spi_pads = { 45, 47, 48, 49 },
		.col_offset = 20, .id = { 0x01, 0x80, 0x01 },
	},
	.light_pins = { .i2c = { .bus = 0, .sda = 6, .scl = 5, .func = 0, .addr = 0x29 }, .profile = &tsl258x_41mm },
	.touch_pins = { .i2c = { .bus = 0, .sda = 6, .scl = 5, .func = 0, .addr = 0x24 }, .irq = 23, .reset = 22, .power_gpio = 12 },
};
