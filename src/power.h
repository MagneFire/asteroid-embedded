/* The sleep and wake policy: the watch sleeps SLEEP_AFTER_MS after the
 * last activity or on request, into the always-on face (ambient) or
 * with the panel off, and wakes on request. power_update makes the
 * transition and says which; power_idle waits for the next thing to
 * do, parking the cluster when it can; power_activity and
 * power_request are the inputs; power_keep_awake holds off the timeout
 * (not a request) for testing over the console. */
#ifndef POWER_H
#define POWER_H
#include <stdint.h>
#include <stdbool.h>
#include "asteroid.h"
#include "power_policy.h"
#include "off_wrist.h"

struct app_caps;

enum power_change {
	POWER_NONE,
	POWER_SLEPT,
	POWER_WOKE
};

void power_init(const struct app_caps *caps);
void power_activity(uint32_t now);
void power_keep_awake(bool on);
void power_request(bool sleep);
/* A wake request, with the cause logged if it wakes the watch. The first
 * request of a pass gives the cause. */
void power_wake(const char *cause);
/* Takes back a power_wake if this was its cause. */
void power_wake_cancel(const char *cause);
/* Asleep with the screen dark, shows the always-on face for a while. */
void power_peek(const char *cause, bool light);
void power_charger_plugged(uint32_t now);
enum power_change power_update(uint32_t *now);
bool power_is_awake(void);
/* Each pass, also asleep: keeps the time the cable left. */
void power_nightstand_step(bool cable, uint32_t now);
bool power_is_nightstand(void);
uint32_t power_get_next_ms(void);
void power_set_brightness(void);
/* Each pass: awake, the brightness follows the light sensor, unless
 * something else is holding the brightness. */
void power_light(uint32_t now, bool hold);
void power_tick(void);
/* precise: app_next_ms is a short wait that must not be rounded up to
 * the second's tick. */
void power_idle(uint32_t app_next_ms, const char *why, bool precise);
void power_rest(uint32_t next_ms);
/* Returns only if the hub did not take it on. */
void power_timepiece(void);
void power_screen_gone(void);
uint32_t power_take_wakeups(void) __attribute__((warn_unused_result));
/* What ended the sleeps since the last call, most first. */
const char *power_take_woke_by(void) __attribute__((warn_unused_result));
uint32_t power_take_slept_ms(uint32_t now) __attribute__((warn_unused_result));
/* For tuning over the console: the last peek's lux and light, and a
 * light that every peek uses in place of the one for the room. */
int32_t power_peek_tilt_light(struct tilt_light *light);
void power_tilt_light_fix(const struct tilt_light *light);
/* Awake, the time the core waited with nothing to do, since the last
 * call. */
void power_count_idle(uint32_t us);
uint32_t power_take_idle_us(void) __attribute__((warn_unused_result));
/* While the application processor has the panel the watch stays
 * asleep with the screen off. */
void power_lend_display(bool lent);
/* The next wake from a dark panel starts at no brightness and reaches
 * the set one over ms; 0 for none. */
void power_fade_in(uint32_t ms);
/* The always-on face drawn again on the next pass, as at a new minute. */
void power_ambient_redraw(void);
/* The picture to fade in is on the panel. */
void power_fade_shown(uint32_t now);
bool power_is_display_lent(void);
/* A tilt can light the screen behind something else that shows the
 * time: the hub's display or the hands. */
bool power_has_tilt_light(void);
/* Asleep with the always-on face up, which wakes the watch each minute. */
bool power_is_ambient(void);
/* Turning it on also puts the watch to sleep. A restart or the charger ends it. */
bool power_is_cinema_on(void);
void power_set_cinema(bool enabled);
/* Off the wrist or on a shelf: app.c feeds in what shows the watch is
 * worn, a cause for the log with activity, and steps the state once a
 * pass. Asleep off the wrist the always-on face is off, but on the
 * charger the nightstand's follows its own setting. */
enum off_wrist_state power_off_wrist_get_state(void);
/* The wear sensor is sure that it is off. */
bool power_off_wrist_is_hw_off(uint32_t now);
bool power_off_wrist_is_held_by_workout(void);
uint32_t power_off_wrist_get_idle_ms(uint32_t now);
void power_off_wrist_activity(const char *cause, uint32_t now);
void power_off_wrist_tilt(uint32_t now);
void power_off_wrist_steps(uint32_t steps, uint32_t now);
void power_off_wrist_accel(const int16_t accel[3], uint32_t now);
/* A sample was asked for, but did not come. */
void power_off_wrist_no_accel(void);
void power_off_wrist_hw(int on_wrist, uint32_t now);
/* The heart rate sensor found no skin: idle until the next activity. */
void power_off_wrist_no_contact(uint32_t now);
enum off_wrist_state power_off_wrist_step(uint32_t now);
uint32_t power_off_wrist_get_next_ms(uint32_t now);
/* For testing over the console. */
void power_off_wrist_status(say_fn say);
void power_off_wrist_force(enum off_wrist_state state);
void power_off_wrist_timeouts(uint32_t idle_ms, uint32_t deep_ms);
void power_set_charger_aod_ms(uint32_t limit_ms);
#endif
