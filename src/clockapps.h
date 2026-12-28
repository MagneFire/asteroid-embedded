/* The clock apps: the timer, the stopwatch and the ringing of an alarm
 * or the timer, kept out of the main loop. clockapps_tick advances them
 * and says when the watch should wake for one; clockapps_event takes
 * the UI events they own; clockapps_refresh pushes their state to the
 * UI while the watch is awake; clockapps_on_sleep snoozes an alarm the
 * watch sleeps through; clockapps_get_next_ms says how long the watch may
 * sleep before one is due, clockapps_get_awake_next_ms how long the watch
 * may wait awake before one shows a change. */
#ifndef CLOCKAPPS_H
#define CLOCKAPPS_H
#include <stdint.h>
#include <stdbool.h>

struct app_caps;
struct ui_event;

void clockapps_init(const struct app_caps *caps);
bool clockapps_event(const struct ui_event *event, uint32_t now);
bool clockapps_tick(uint32_t now);
void clockapps_refresh(uint32_t now);
void clockapps_on_sleep(void);
uint32_t clockapps_get_next_ms(uint32_t now);
uint32_t clockapps_get_awake_next_ms(uint32_t now);
bool clockapps_is_ringing(void);
uint32_t clockapps_get_stopwatch_ms(uint32_t now);
uint32_t clockapps_get_timer_ms(uint32_t now, uint32_t *set_ms);
void clockapps_show_alarms(void);
#endif
