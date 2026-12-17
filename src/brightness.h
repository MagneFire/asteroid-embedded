/* The panel's level while awake. */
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
uint32_t brightness_next_ms(uint32_t now);
/* Before the always-on face reads the sensor. */
void brightness_slept(uint32_t now);
void brightness_wake_dark(void);
void brightness_woke(uint32_t now, bool from_dark);
void brightness_fade_in(uint32_t ms);
void brightness_fade_shown(uint32_t now);
bool brightness_auto(void);
int brightness_wanted(void);
#endif
