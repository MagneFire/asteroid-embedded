#include <stdio.h>
#include "asteroid.h"
#include "board/board.h"
#include "brightness_policy.h"
#include "check.h"

const struct board *board;

void gpio_set(unsigned n, unsigned v)
{
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return -1;
}

static void tilt_light(void)
{
	struct tilt_light dark = brightness_calc_tilt_light(0, TILT_LIGHT_AUTO),
			  dim = brightness_calc_tilt_light(30, TILT_LIGHT_AUTO);
	CHECK(dark.dbv && dark.red);
	CHECK(dim.dbv > dark.dbv && !dim.red);
	struct tilt_light floor = brightness_calc_tilt_light(TILT_LIGHT_DARK_LUX, TILT_LIGHT_AUTO);
	CHECK(floor.dbv == dark.dbv && floor.red);
	CHECK(!brightness_calc_tilt_light(TILT_LIGHT_DARK_LUX + 1, TILT_LIGHT_AUTO).red);
	CHECK(!brightness_calc_tilt_light(5000, TILT_LIGHT_AUTO).dbv);
	CHECK(brightness_calc_tilt_light(30, TILT_LIGHT_RED).red);
	CHECK(!brightness_calc_tilt_light(0, TILT_LIGHT_WHITE).red);
	struct tilt_light none = brightness_calc_tilt_light(-1, TILT_LIGHT_AUTO);
	CHECK(none.dbv && !none.red);
	struct tilt_light prev = brightness_calc_tilt_light(0, TILT_LIGHT_WHITE);
	for (int32_t lux = 1; lux < 2000; lux++) {
		struct tilt_light light = brightness_calc_tilt_light(lux, TILT_LIGHT_WHITE);
		CHECK(!light.dbv || light.dbv * light.pixel >= prev.dbv * prev.pixel);
		prev = light;
	}
}

static void cinema(void)
{
	for (int percent = 0; percent <= 100; percent++) {
		CHECK(brightness_clamp_awake_percent(percent, false) == percent);
		CHECK(brightness_clamp_awake_percent(percent, true) ==
		      (percent < 10 ? percent : 10));
	}
}

static void aod_level(void)
{
	CHECK(brightness_calc_aod_level(0, 0) == AOD_BRIGHTNESS * 255 / 100);
	CHECK(brightness_calc_aod_level(100, 0) == AOD_BRIGHTNESS * 255 / 100);
	CHECK(brightness_calc_aod_level(20, 60) == 30);
	CHECK(brightness_calc_aod_level(20, 38) == 19);
	CHECK(brightness_calc_aod_level(100, 60) == AOD_BRIGHTNESS * 255 / 100);
	CHECK(brightness_calc_aod_level(4, 38) == 10);
	CHECK(brightness_calc_aod_level(0, 60) == 10);
}

/* The vendor's curve written out, to compare the table with. */
static uint8_t old_code(uint32_t lux)
{
	static const int32_t low[] = { -44773, 6893285, 23168221 };
	static const int32_t mid[] = { -141, 358959, 274671182 };
	static const int32_t high[] = { -74, 529533, 37559974 };
	int32_t x = lux > 2330 ? 2330 : (int32_t)lux;
	const int32_t *z = x <= 86 ? low : x <= 999 ? mid : high;
	int32_t code = (z[0] * x * x + z[1] * x + z[2]) / 10000000;
	return code > 36 ? 36 : (uint8_t)code;
}

static void aod_code(void)
{
	const struct lux_curve *c = &lm3535_aod_curve;
	CHECK(brightness_calc_aod_code(c, -1, 36) == 36);
	CHECK(brightness_calc_aod_code(NULL, 500, 36) == 36);
	CHECK(brightness_calc_aod_code(NULL, -1, 0) == 0);
	CHECK(brightness_calc_aod_code(c, 0, 36) == 2);
	CHECK(brightness_calc_aod_code(c, 2, 36) == 3);
	CHECK(brightness_calc_aod_code(c, 85, 36) == 28);
	CHECK(brightness_calc_aod_code(c, 86, 36) == 28);
	CHECK(brightness_calc_aod_code(c, 87, 36) == 30);
	CHECK(brightness_calc_aod_code(c, 88, 36) == 30);
	CHECK(brightness_calc_aod_code(c, 265, 36) == 35);
	CHECK(brightness_calc_aod_code(c, 266, 36) == 36);
	CHECK(brightness_calc_aod_code(c, 999, 36) == 36);
	CHECK(brightness_calc_aod_code(c, 1000, 36) == 36);
	CHECK(brightness_calc_aod_code(c, 2330, 36) == 36);
	CHECK(brightness_calc_aod_code(c, 989168, 36) == 36);
	for (int32_t l = 1; l < 3000; l++) {
		CHECK(brightness_calc_aod_code(c, l, 36) >= brightness_calc_aod_code(c, l - 1, 36));
		CHECK(brightness_calc_aod_code(c, l, 36) <= 36);
	}
	for (int32_t l = 0; l < 5000; l++)
		CHECK(brightness_calc_aod_code(c, l, 36) == old_code((uint32_t)l));
}

static void fade(void)
{
	CHECK(brightness_calc_fade(0, 100, 0, 1000) == 0);
	CHECK(brightness_calc_fade(0, 100, 500, 1000) == 50);
	CHECK(brightness_calc_fade(100, 0, 250, 1000) == 75);
	CHECK(brightness_calc_fade(20, 60, 999, 1000) == 59);
	CHECK(brightness_calc_fade(20, 60, 1000, 1000) == 60);
	CHECK(brightness_calc_fade(20, 60, 5000, 1000) == 60);
	CHECK(brightness_calc_fade(0, 80, 8, 16) == 40);
}

int main(void)
{
	tilt_light();
	cinema();
	aod_level();
	aod_code();
	fade();
	puts(failures ? "brightness_test: FAILED" : "brightness_test: ok");
	return failures != 0;
}
