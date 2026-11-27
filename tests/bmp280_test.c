/* The BMP280's compensation against the datasheet's worked example, and
 * a forced conversion read only once it is done. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "sensors/bmp280.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board test_board = {
	.mag_i2c = { .bus = 1, .sda = 6, .scl = 7, .func = 3, .addr = 0x0c }
};
const struct board *board = &test_board;

/* The datasheet's calibration, as the chip lays it out from 0x88. */
static const uint16_t words[12] = { 27504, 26435, (uint16_t)-1000, 36477, (uint16_t)-10685, 3024,
				    2855,  140,   (uint16_t)-7,    15500, (uint16_t)-14600, 6000 };
static uint8_t regs[256];
static uint32_t now;
static bool absent, converting;

uint32_t time_ms(void)
{
	return now;
}

void log_printf(const char *fmt, ...)
{
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(bus == 1 && addr == 0x76 && wn);
	if (absent)
		return -2;
	if (wn == 2) {
		/* CONFIG left as it was while another OS's conversion runs. */
		if (w[0] == 0xf5 && converting)
			return 0;
		regs[w[0]] = w[1];
		/* A forced conversion: measuring until read 14 ms on. */
		if (w[0] == 0xf4 && (w[1] & 3) == 1)
			regs[0xf3] = 0x08;
		return 0;
	}
	memcpy(r, regs + w[0], rn);
	return 0;
}

int main(void)
{
	struct bmp280_calib c;
	uint8_t b[24];
	for (int i = 0; i < 12; i++) {
		b[2 * i] = (uint8_t)words[i];
		b[2 * i + 1] = (uint8_t)(words[i] >> 8);
	}
	bmp280_calib_parse(b, &c);
	CHECK(c.t1 == 27504 && c.t3 == -1000 && c.p2 == -10685 && c.p9 == 6000);
	/* 100653.25 Pa at 25.08 degC, as the datasheet's own code gives. */
	CHECK(bmp280_compensate(&c, 519888, 415148) == 25767233);
	struct bmp280_calib zero = { 0 };
	CHECK(bmp280_compensate(&zero, 519888, 415148) == 0);

	/* Not there: no reading, asked again next time. */
	int32_t p = 0;
	absent = true;
	CHECK(!bmp280_start() && !bmp280_read(&p));
	absent = false;

	regs[0xd0] = 0x58;
	memcpy(regs + 0x88, b, sizeof b);
	/* 415148 and 519888 as the chip's 20-bit fields. */
	const uint8_t data[6] = { 415148 >> 12, (415148 >> 4) & 0xff, (415148 & 0xf) << 4,
				  519888 >> 12, (519888 >> 4) & 0xff, (519888 & 0xf) << 4 };
	memcpy(regs + 0xf7, data, sizeof data);
	/* The filter left on, not taken at first: started once it is off. */
	regs[0xf5] = 0x1c;
	converting = true;
	CHECK(!bmp280_start() && regs[0xf5] == 0x1c);
	converting = false;
	CHECK(bmp280_start() && regs[0xf4] == 0x2d && regs[0xf5] == 0);
	CHECK(!bmp280_read(&p));
	now += 14;
	CHECK(!bmp280_read(&p));
	regs[0xf3] = 0;
	CHECK(bmp280_read(&p));
	/* 1006.53 hPa in 1/4096. */
	CHECK(p == 4122757);
	CHECK(!bmp280_read(&p));

	printf(failures ? "bmp280_test: %d failures\n" : "bmp280_test: ok\n", failures);
	return failures != 0;
}
