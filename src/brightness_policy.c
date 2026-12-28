#include "brightness_policy.h"

#define AOD_MIN_LEVEL 10

int brightness_clamp_awake_percent(int percent, bool cinema)
{
	return cinema && percent > CINEMA_BRIGHTNESS ? CINEMA_BRIGHTNESS : percent;
}

uint8_t brightness_calc_aod_level(int awake_percent, unsigned percent)
{
	int max = AOD_BRIGHTNESS * 255 / 100;
	if (!percent)
		return (uint8_t)max;
	int level = awake_percent * 255 * (int)percent / 10000;
	if (level > max)
		level = max;
	return (uint8_t)(level < AOD_MIN_LEVEL ? AOD_MIN_LEVEL : level);
}

uint8_t brightness_calc_aod_code(const struct lux_curve *curve, int32_t lux, uint8_t fixed)
{
	if (lux < 0 || !curve)
		return fixed;
	int32_t x = lux > curve->max_lux ? curve->max_lux : lux;
	const struct lux_range *range = curve->range;
	while (range < curve->range + curve->ranges - 1 && x > range->to_lux)
		range++;
	int32_t code =
		(range->coeffs[0] * x * x + range->coeffs[1] * x + range->coeffs[2]) / curve->den;
	return code > curve->max_code ? curve->max_code : (uint8_t)code;
}

/* Below the panel's lowest level the pixels can dim it further. */
static const struct {
	int32_t below_lux;
	uint8_t dbv, pixel;
} tilt_light_steps[] = {
	{ TILT_LIGHT_DARK_LUX + 1, 10, 255 },
	{ 50, 20, 255 },
	{ 150, 60, 255 },
	{ 400, 140, 255 },
};

struct tilt_light brightness_calc_tilt_light(int32_t lux, int color)
{
	struct tilt_light b = { 0 };
	/* Without a reading, take the room to be dim: too little light still shows the time. */
	if (lux < 0) {
		b.dbv = 10;
		b.pixel = 255;
	}
	for (unsigned i = 0; lux >= 0 && i < sizeof(tilt_light_steps) / sizeof(tilt_light_steps[0]);
	     i++) {
		if (lux < tilt_light_steps[i].below_lux) {
			b.dbv = tilt_light_steps[i].dbv;
			b.pixel = tilt_light_steps[i].pixel;
			break;
		}
	}
	b.red = color == TILT_LIGHT_RED ||
		(color == TILT_LIGHT_AUTO && lux >= 0 && lux <= TILT_LIGHT_DARK_LUX);
	return b;
}

int brightness_calc_fade(int from, int target, uint32_t gone, uint32_t fade_ms)
{
	return gone >= fade_ms ? target : from + (target - from) * (int)gone / (int)fade_ms;
}
