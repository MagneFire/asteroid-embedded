/* The panel's level awake, for the always-on face and behind a peek. */
#ifndef BRIGHTNESS_H
#define BRIGHTNESS_H
#include <stdint.h>
#include <stdbool.h>
#include "brightness_policy.h"

void brightness_init(bool have_display);
/* Sets the level at once and ends a fade. */
void brightness_apply(void);
void brightness_pass(uint32_t now, bool hold);
/* Once a second while awake. */
void brightness_tick(void);
/* UINT32_MAX for nothing to wait for. */
uint32_t brightness_get_next_ms(uint32_t now);
/* Before the always-on face reads the sensor. */
void brightness_slept(uint32_t now);
void brightness_wake_dark(void);
void brightness_woke(uint32_t now, bool from_dark);
void brightness_fade_in(uint32_t ms);
void brightness_fade_shown(uint32_t now);
/* Before and after the always-on face's draw. */
void brightness_aod_begin(void);
void brightness_aod_show(bool entering);

enum peek_lux {
	PEEK_LUX_WAIT,
	PEEK_LUX_READY,
	PEEK_LUX_CHANGED
};

enum peek_lux brightness_peek_step(uint32_t now, bool lit);
struct tilt_light brightness_peek_tilt_light(void);
void brightness_peek_end(void);
/* For the console. */
int32_t brightness_peek_seen(struct tilt_light *light);
void brightness_peek_fix(const struct tilt_light *light);
#endif
