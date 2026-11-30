/* The BH1721FVC driver against a fake sensor. */
#include <stdio.h>
#include <string.h>
#include "sensors/light_bh1721.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board test_board = {
	.light_pins = { .i2c = { .bus = 1, .addr = 0x23 }, .reset_gpio = 10 },
};
const struct board *board = &test_board;

static uint32_t now;
static bool absent, reset_high, powered, auto_mode;
static uint16_t raw_count;

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t ms)
{
	now += ms;
}

void log_printf(const char *fmt, ...)
{
}

void gpio_set(unsigned n, unsigned v)
{
	if (n == 10)
		reset_high = v != 0;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	CHECK(n == 10 && dir == GPIO_OUTPUT);
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	CHECK(bus == 1 && reset_high);
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(bus == 1 && addr == 0x23 && reset_high);
	if (absent)
		return -2;
	if (wn == 1 && rn == 0) {
		if (w[0] == CMD_POWER_DOWN) {
			powered = false;
			auto_mode = false;
		} else if (w[0] == CMD_POWER_ON) {
			powered = true;
		} else if (w[0] == CMD_AUTO) {
			CHECK(powered);
			auto_mode = true;
		}
		return 0;
	}
	if (wn == 0 && rn == 2) {
		CHECK(powered && auto_mode);
		r[0] = (uint8_t)(raw_count >> 8);
		r[1] = (uint8_t)raw_count;
		return 0;
	}
	return -1;
}

int main(void)
{
	absent = true;
	CHECK(!bh1721_init());
	CHECK(reset_high);

	absent = false;
	CHECK(bh1721_init());
	CHECK(!powered);

	/* Dark counts <= 2 clamp to 0 lux and power down after finish(). */
	raw_count = 2;
	bh1721_start();
	CHECK(powered && auto_mode);
	CHECK(bh1721_finish() == 0);
	CHECK(!powered);
	CHECK(bh1721_finish() == -1);

	/* Sony calibration: (raw - 2) * 12, clamped to 10240. */
	raw_count = 102;
	bh1721_start();
	CHECK(bh1721_finish() == 1200);

	raw_count = 5000;
	bh1721_start();
	CHECK(bh1721_finish() == 10240);

	/* Kept on: returns -1 before 210 ms without blocking, then reads cleanly. */
	raw_count = 12;
	bh1721_keep(true);
	CHECK(powered && auto_mode);
	CHECK(bh1721_finish() == -1);
	now += CONVERSION_MS;
	CHECK(bh1721_finish() == 120);
	CHECK(powered);
	bh1721_keep(false);
	CHECK(!powered);

	if (!failures)
		printf("bh1721: ok\n");
	return failures != 0;
}
