/* The calls passed on to the watch's drivers. */
#ifndef DRIVERS_H
#define DRIVERS_H
#include <stdbool.h>
#include <stdint.h>
#include "asteroid.h"

/* Puts the board's chips_off to sleep; false when it has none. */
bool board_power_off_chips(void);

bool haptics_init(void);
void haptics_play(const uint16_t *on_off_ms, unsigned count);
void haptics_poll(void);
bool haptics_is_busy(void);
/* A short pulse for a crown step. */
void haptics_play_tick(void);
void haptics_set_ticks(bool enabled);
uint32_t haptics_get_next_ms(void);
/* Silent while held, as while another processor has the motor's bus. */
void haptics_hold(bool hold);

/* The watch's battery driver (board->battery_driver). */
void batt_init(void);
void batt_poll(void);
uint32_t batt_get_next_ms(void);
uint32_t batt_get_percent(void);
bool batt_is_charging(void);
bool batt_has_cable(void);
bool batt_is_on_usb(void);
void batt_cable_irq_init(void);
bool batt_take_cable_irq(void) __attribute__((warn_unused_result));
void batt_set_asleep(bool asleep);
uint32_t batt_read_mv(void);
int32_t batt_read_ua(void);
int32_t batt_take_avg_ua(void) __attribute__((warn_unused_result));
bool batt_has_current_age(void);
uint32_t batt_get_ua_age_ms(void);
const char *batt_read_status(void);

/* The watch's light sensor (board->light): light_finish gives the lux
 * since light_start, or -1 without a reading. */
void light_init(void);
void light_start(void);
/* Holds the sensor powered between readings, for reading it often. */
void light_keep(bool powered);
int32_t light_finish(void);
/* The console's light command, by default what went into the last
 * reading. */
void light_command(const char *args, say_fn say);

/* The watch's wear sensor (board->wear), apart from the hub. Without
 * one, or before its first reading, wear_get_on_wrist is the hub's
 * hub_get_on_wrist: 1 on the wrist, 0 off it, -1 unknown. */
bool wear_init(void);
void wear_poll(void);
/* Called on each pass: off, the sensor stops, the hub's too, and
 * wear_poll is not. */
void wear_set_enabled(bool enabled);
bool wear_is_present(void);
int wear_get_on_wrist(void);
uint32_t wear_get_next_ms(void);
void wear_status(say_fn say);

/* The watch's hands (board->hands), on a watch that has them. */
bool hands_init(void);
void hands_set_time(void);
void hands_aside(bool aside);
void hands_status(say_fn say);
void hands_move(uint8_t minute, uint8_t hour, uint8_t opts);
void hands_move_one(uint8_t hand, uint8_t pos, uint8_t opts);
void hands_calibrate(uint8_t hand, bool ccw, uint8_t steps);

/* The watch's crown (board->crown): crown_poll gives the counts turned
 * since the last call, positive one way and negative the other. */
bool crown_init(void);
int32_t crown_poll(void);
void crown_set_asleep(bool asleep);
void crown_stats(uint32_t *irqs, uint32_t *errors);
#endif
