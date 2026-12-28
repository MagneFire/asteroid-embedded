/* LM3630A LED driver for the LCD's backlight, on I2C with a hardware
 * enable line, set up as u-boot does for its splash: LED A alone, linear,
 * the brightness over I2C and the chip's PWM input ignored. Off is the
 * vendor's: LED A off and the chip asleep, which keeps its registers, with
 * the line left high. Codes below 4 do not light the LEDs and are off too.
 * The line's pad can also be PWM2, which would switch the chip on and off:
 * it is only ever a GPIO here. A chip that does not answer keeps the
 * bootloader's light. */
#include "asteroid.h"
#include "board/board.h"

#define BUS         (board->backlight_pins.i2c.bus)
#define ADDR        (board->backlight_pins.i2c.addr)
#define GPIO_ENABLE (board->backlight_pins.enable)
#define BUS_HZ      400000

#define REG_CTRL      0x00
#define REG_BRT_A     0x03
#define CTRL_LED_A    BIT(2)
#define CTRL_LINEAR_A BIT(4)
#define CTRL_SLEEP    BIT(7)
#define CODE_MIN      4

/* u-boot's values, in its order: control, configuration, boost, both
 * full scale currents, the ramps, interrupt status, PWM filter and
 * register 0x12. */
static const uint8_t setup[][2] = {
	{ REG_CTRL, CTRL_LINEAR_A | CTRL_LED_A },
	{ 0x01, 0x00 },
	{ 0x02, 0x38 },
	{ 0x05, 0x14 },
	{ 0x06, 0x1f },
	{ 0x07, 0x12 },
	{ 0x08, 0x09 },
	{ 0x09, 0x02 },
	{ 0x50, 0x03 },
	{ 0x12, 0x94 },
};

static bool lit, known;

static bool lm3630a_init(void)
{
	gpio_set(GPIO_ENABLE, 1);
	gpio_config(GPIO_ENABLE, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_set(GPIO_ENABLE, 1);
	delay_ms(1);
	int ret = i2c_init(BUS, board->backlight_pins.i2c.sda, board->backlight_pins.i2c.scl,
			   board->backlight_pins.i2c.func, BUS_HZ);
	uint8_t code = 0;
	if (!ret)
		ret = i2c_reg_read(BUS, ADDR, REG_BRT_A, &code, 1);
	for (unsigned i = 0; !ret && i < ARRAY_SIZE(setup); i++)
		ret = i2c_reg_write(BUS, ADDR, setup[i][0], setup[i][1]);
	if (ret) {
		log_printf("backlight: lm3630a not found (%d)\n", ret);
		known = false;
		lit = true;
		return false;
	}
	known = true;
	lit = true;
	log_printf("backlight: lm3630a, code %02x from the bootloader\n", code);
	return true;
}

static void lm3630a_set_code(uint8_t code)
{
	if (code < CODE_MIN) {
		if (!known || lit) {
			if (i2c_reg_write(BUS, ADDR, REG_CTRL, CTRL_LINEAR_A) ||
			    i2c_reg_write(BUS, ADDR, REG_CTRL, CTRL_LINEAR_A | CTRL_SLEEP)) {
				log_printf("backlight: lm3630a off failed\n");
				known = false;
				return;
			}
			known = true;
			lit = false;
		}
		return;
	}
	if (known && lit) {
		if (i2c_reg_write(BUS, ADDR, REG_BRT_A, code))
			known = false;
		return;
	}
	/* The brightness goes in before the LEDs are switched on, as the
	 * vendor writes it. */
	if (i2c_reg_write(BUS, ADDR, REG_CTRL, CTRL_LINEAR_A)) {
		known = false;
		return;
	}
	delay_ms(1);
	if (!i2c_reg_write(BUS, ADDR, REG_BRT_A, code) &&
	    !i2c_reg_write(BUS, ADDR, REG_CTRL, CTRL_LINEAR_A | CTRL_LED_A)) {
		known = true;
		lit = true;
	} else {
		known = false;
	}
}

static void lm3630a_set(uint8_t level)
{
	lm3630a_set_code(level);
}

const struct backlight_driver backlight_lm3630a = { .init = lm3630a_init,
						    .set = lm3630a_set,
						    .set_code = lm3630a_set_code };
