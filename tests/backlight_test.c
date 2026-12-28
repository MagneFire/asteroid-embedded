/* The LM3535's brightness curve and its driver. */
#include <stdio.h>
#include "board/board.h"
#include "display/backlight_lm3535.c"
#include "check.h"

static const struct board test_board;
const struct board *board = &test_board;

/* The last value written to each register and the enable line. */
static uint8_t regs[256];
static unsigned enable_line;

void gpio_set(unsigned n, unsigned v)
{
	enable_line = v;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	if (wn == 2)
		regs[w[0]] = w[1];
	return 0;
}

static void driver_test(void)
{
	const struct backlight_driver *d = &backlight_lm3535;
	CHECK(d->init());
	/* A code goes to the chip as it is, under the curve's lowest step. */
	d->set_code(36);
	CHECK(regs[REG_BRIGHT_A] == 36);
	d->set(100);
	CHECK(regs[REG_BRIGHT_A] == lm3535_calc_code(100));
	/* A code comes back from dark with the banks on. */
	d->set(0);
	CHECK(regs[REG_BRIGHT_A] == 0 && regs[REG_ENABLE] == 0 && !enable_line);
	d->set_code(36);
	CHECK(regs[REG_BRIGHT_A] == 36 && regs[REG_ENABLE] == BANKS_ON && enable_line);
}

int main(void)
{
	driver_test();
	CHECK(lm3535_calc_code(0) == 0);
	CHECK(lm3535_calc_code(4) == 0);
	CHECK(lm3535_calc_code(5) == LM3535_DIM);
	CHECK(lm3535_calc_code(9) == LM3535_DIM);
	CHECK(lm3535_calc_code(10) == 67);
	CHECK(lm3535_calc_code(255) == 108);
	/* It only goes up and stays in range. */
	for (int l = 11; l < 256; l++) {
		CHECK(lm3535_calc_code((uint8_t)l) >= lm3535_calc_code((uint8_t)(l - 1)));
		CHECK(lm3535_calc_code((uint8_t)l) <= LM3535_MAX);
	}
	puts(failures ? "backlight_test: FAILED" : "backlight_test: ok");
	return failures != 0;
}
