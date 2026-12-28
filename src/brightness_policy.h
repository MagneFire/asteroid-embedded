/* The panel's light for each state, no hardware involved. */
#ifndef BRIGHTNESS_POLICY_H
#define BRIGHTNESS_POLICY_H
#include <stdint.h>
#include <stdbool.h>

#define AOD_BRIGHTNESS    18
#define CINEMA_BRIGHTNESS 10

enum tilt_light_color {
	TILT_LIGHT_AUTO,
	TILT_LIGHT_WHITE,
	TILT_LIGHT_RED
};

/* The catfish hub reports anything darker as this. */
#define TILT_LIGHT_DARK_LUX 20

/* A dbv of 0 leaves the screen dark. */
struct tilt_light {
	uint8_t dbv, pixel;
	bool red;
};

/* Lux to a backlight code: a parabola per range, in units of 1/den of a code. */
struct lux_range {
	int32_t to_lux, coeffs[3];
};

struct lux_curve {
	int32_t max_lux, den;
	uint8_t max_code, ranges;
	const struct lux_range *range;
};

/* The awake level in per cent, dimmed in cinema mode. */
int brightness_clamp_awake_percent(int percent, bool cinema);
uint8_t brightness_calc_aod_level(int awake_percent, unsigned percent);
/* Gives fixed without a reading or a curve. */
uint8_t brightness_calc_aod_code(const struct lux_curve *curve, int32_t lux, uint8_t fixed);
/* lux is -1 without a reading. */
struct tilt_light brightness_calc_tilt_light(int32_t lux, int color);
int brightness_calc_fade(int from, int target, uint32_t gone, uint32_t fade_ms);
#endif
