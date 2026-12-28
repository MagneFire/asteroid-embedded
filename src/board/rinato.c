/* Samsung Gear 2 and Gear 2 Neo (rinato), Exynos 3250 watches. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/max17048.h"
#include "soc/max77836.h"

static const struct board_reg rinato_charger_setup[] = {
	{ MAX77836_CHGCTRL1, 0x70, 0x20 }, /* fast charge timer 5 h */
	{ MAX77836_CHGCTRL3, 0x0f, 0x0f }, /* 4.35 V */
	{ MAX77836_CHGCTRL4, 0x1f, 0x12 }, /* 150 mA */
	{ MAX77836_CHGCTRL5, 0x0f, 0x00 }, /* done at 7.5 mA */
	{ MAX77836_CHGCTRL6, 0x20, 0x00 }, /* no auto stop */
	{ MAX77836_CHGCTRL7, 0x03, 0x02 }, /* input overvoltage at 6.5 V */
};

static const struct max17048_cell rinato_cell = {
	71, 98, -8, 1000, 50, -1600, -9200,
};
static const struct max17048_cell rinato_neo_cell = {
	71, 88, -8, 1000, 50, -1600, -9200,
};

static const char *const firmware_dirs[] = { "/usr/lib/firmware/brcm/", "/usr/lib/firmware/",
					     "/lib/firmware/", NULL };

#define RINATO_NAME "rinato"
_Static_assert(sizeof(RINATO_NAME) - 1 <= 8, "name does not fit in the advertising data");

#define RINATO(cell_)                                                                          \
	{                                                                                      \
		.name = RINATO_NAME,                                                           \
		.compatible = "samsung,rinato",                                                \
		.panel = { .width = 320, .height = 320 },                                      \
		.battery_driver = &battery_max77836,                                           \
		.key_gpio = { GPX2(7) },                                                       \
		.touch = &touch_mms128s,                                                       \
		.touch_pins = { .i2c = { 2, GPA0(6), GPA0(7), 3, 0x48 },                       \
				.irq = GPX3(5),                                                \
				.ldo = 15,                                                     \
				.ldo_uv = 3300000,                                             \
				.ldo_io = 19,                                                  \
				.ldo_io_uv = 1800000 },                                        \
		.gauge = { .i2c = { 1, GPD1(2), GPD1(3), 2, MAX17048_ADDR },                   \
			   .cell_17048 = cell_ },                                              \
		.charger = { .i2c = { I2C_GPIO_BUS, GPD0(2), GPD0(3), 0, MAX77836_MUIC_ADDR }, \
			     .irq = GPX1(5),                                                   \
			     .setup = rinato_charger_setup,                                    \
			     .setup_n = ARRAY_SIZE(rinato_charger_setup),                      \
			     .cell_mah = 300 },                                                \
		.fuel_gauge = &gauge_max17048,                                                 \
		.hub = &hub_ssp,                                                               \
		.hub_pins = { .spi = 0,                                                        \
			      .gpio = GPB(0),                                                  \
			      .func = 2,                                                       \
			      .cs = GPB(1),                                                    \
			      .reset = GPX0(5),                                                \
			      .up_int = GPX0(2),                                               \
			      .mpm = GPX0(2),                                                  \
			      .dn_int = GPX0(0),                                               \
			      .dn_ack = GPX0(4),                                               \
			      .ldo = 24,                                                       \
			      .ldo_uv = 3300000 },                                             \
		.heart_rate = true,                                                            \
		.motor = &motor_ldo,                                                           \
		.motor_pins = { .ldo = REGULATOR_MAX77836_LDO(1), .ldo_uv = 2700000 },         \
		.bt = { .uart = 0,                                                             \
			.gpio = GPA0(0),                                                       \
			.func = 2,                                                             \
			.reg_on = GPE0(0),                                                     \
			.dev_wake = GPX3(1),                                                   \
			.host_wake = GPX2(6),                                                  \
			.mpm = GPX2(6),                                                        \
			.dev_wake_active = true,                                               \
			.host_wake_active = true,                                              \
			.ldo = REGULATOR_S2MPS14_BT_32KHZ,                                     \
			.uart_first = true,                                                    \
			.host_wake_strap = true,                                               \
			.patch = "BCM.hcd",                                                    \
			.addr_part = "csa",                                                    \
			.addr_path = "/bluetooth/.bd_addr",                                    \
			.sleep_mode = { 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0 },                  \
			.uart_clk_48m = true },                                                \
		.crash_to_fastboot = true,                                                     \
		.firmware_dirs = firmware_dirs,                                                \
		.firmware_part = "user",                                                       \
		.userdata_part = "user",                                                       \
		.store_part = { "ramdisk1", 90112, 16384 },                                    \
	}

const struct board board_rinato = RINATO(&rinato_cell);
const struct board board_rinato_neo = RINATO(&rinato_neo_cell);
