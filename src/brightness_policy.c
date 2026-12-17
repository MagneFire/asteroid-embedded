#include "brightness_policy.h"

#define AOD_MIN_LEVEL 10

uint8_t brightness_aod_level(int awake_pct, unsigned pct)
{
	int max = AOD_BRIGHTNESS * 255 / 100;
	if (!pct)
		return (uint8_t)max;
	int level = awake_pct * 255 * (int)pct / 10000;
	if (level > max)
		level = max;
	return (uint8_t)(level < AOD_MIN_LEVEL ? AOD_MIN_LEVEL : level);
}

uint8_t brightness_aod_code(const struct lux_curve *c, int32_t lux, uint8_t fixed)
{
	if (lux < 0 || !c)
		return fixed;
	int32_t x = lux > c->max_lux ? c->max_lux : lux;
	const struct lux_range *r = c->range;
	while (r < c->range + c->ranges - 1 && x > r->to_lux)
		r++;
	int32_t code = (r->z[0] * x * x + r->z[1] * x + r->z[2]) / c->den;
	return code > c->max_code ? c->max_code : (uint8_t)code;
}

/* Below the panel's lowest level the pixels can dim it further. */
static const struct {
	int32_t below_lux;
	uint8_t dbv, pixel;
} backlight_steps[] = {
	{ BACKLIGHT_DARK_LUX + 1, 10, 255 },
	{ 50, 20, 255 },
	{ 150, 60, 255 },
	{ 400, 140, 255 },
};

struct backlight brightness_backlight(int32_t lux, int color)
{
	struct backlight b = { 0 };
	/* Without a reading, take the room to be dim: too little light still shows the time. */
	if (lux < 0) {
		b.dbv = 10;
		b.pixel = 255;
	}
	for (unsigned i = 0; lux >= 0 && i < sizeof(backlight_steps) / sizeof(backlight_steps[0]);
	     i++) {
		if (lux < backlight_steps[i].below_lux) {
			b.dbv = backlight_steps[i].dbv;
			b.pixel = backlight_steps[i].pixel;
			break;
		}
	}
	b.red = color == BACKLIGHT_RED ||
		(color == BACKLIGHT_AUTO && lux >= 0 && lux <= BACKLIGHT_DARK_LUX);
	return b;
}

int brightness_fade(int from, int to, uint32_t gone, uint32_t fade_ms)
{
	return gone >= fade_ms ? to : from + (to - from) * (int)gone / (int)fade_ms;
}
