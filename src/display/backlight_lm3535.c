/* LM3535 LED driver for the LCD's backlight, on I2C with a hardware
 * enable line. The light sensor stays off and the LEDs on bank A are
 * set directly, in the order the vendor's driver does: enable line,
 * bank enable, trim on the two early chip revisions, then the code.
 * Off is code 0, the banks off and the line low. */
#include "asteroid.h"
#include "board/board.h"
#include "display/lm3535.h"
#include "brightness_policy.h"

#define BUS         (board->backlight_pins.i2c.bus)
#define ADDR        (board->backlight_pins.i2c.addr)
#define GPIO_ENABLE (board->backlight_pins.enable)
#define BUS_HZ      200000

#define REG_ENABLE   0x10
#define REG_CONFIG   0x20
#define REG_OPTIONS  0x30
#define REG_ALS_CTRL 0x50
#define REG_ALS_RES  0x51
#define REG_BRIGHT_A 0xa0
#define REG_TRIM     0xd0
#define BANKS_ON     0x07
#define TRIM_VALUE   0x68
#define REVISION_2   0x02
#define REVISION_3   0x00

/* The vendor's curve, with 86 and 87 lux moved to the ranges its own comment gives them. */
static const struct lux_range aod_ranges[] = {
	{ 86, { -44773, 6893285, 23168221 } },
	{ 999, { -141, 358959, 274671182 } },
	{ 2330, { -74, 529533, 37559974 } },
};

const struct lux_curve lm3535_aod_curve = {
	.max_lux = 2330,
	.den = 10000000,
	.max_code = 36,
	.ranges = ARRAY_SIZE(aod_ranges),
	.range = aod_ranges,
};

static uint8_t revision;
static bool lit;

static void banks_on(void)
{
	gpio_set(GPIO_ENABLE, 1);
	delay_ms(1);
	i2c_reg_write(BUS, ADDR, REG_ENABLE, BANKS_ON);
	if (revision == REVISION_2 || revision == REVISION_3)
		i2c_reg_write(BUS, ADDR, REG_TRIM, TRIM_VALUE);
	lit = true;
}

static bool lm3535_init(void)
{
	gpio_set(GPIO_ENABLE, 1);
	gpio_config(GPIO_ENABLE, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 8);
	delay_ms(1);
	uint8_t reg = REG_ALS_CTRL;
	int ret = i2c_init(BUS, board->backlight_pins.i2c.sda, board->backlight_pins.i2c.scl,
			   board->backlight_pins.i2c.func, BUS_HZ);
	if (!ret)
		ret = i2c_xfer(BUS, ADDR, &reg, 1, NULL, 0);
	delay_ms(1);
	if (!ret)
		ret = i2c_xfer(BUS, ADDR, NULL, 0, &revision, 1);
	if (ret) {
		log_printf("backlight: lm3535 not found (%d)\n", ret);
		return false;
	}
	i2c_reg_write(BUS, ADDR, REG_CONFIG, 0);
	i2c_reg_write(BUS, ADDR, REG_ALS_RES, 0);
	i2c_reg_write(BUS, ADDR, REG_OPTIONS, 0);
	banks_on();
	log_printf("backlight: lm3535 revision %02x\n", revision);
	return true;
}

static void lm3535_set_code(uint8_t code)
{
	if (code && !lit)
		banks_on();
	i2c_reg_write(BUS, ADDR, REG_BRIGHT_A, code);
	if (!code && lit) {
		i2c_reg_write(BUS, ADDR, REG_ENABLE, 0);
		gpio_set(GPIO_ENABLE, 0);
		lit = false;
	}
}

static void lm3535_set(uint8_t level)
{
	lm3535_set_code(lm3535_calc_code(level));
}

const struct backlight_driver backlight_lm3535 = { .init = lm3535_init,
						   .set = lm3535_set,
						   .set_code = lm3535_set_code };
