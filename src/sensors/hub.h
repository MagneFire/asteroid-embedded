#ifndef HUB_H
#define HUB_H
#include <stdbool.h>
#include <stdint.h>
#include "asteroid.h"
#include "device_state.h"

struct hub_climb;

bool hub_init(void);
void hub_poll(void);
int hub_send(const uint8_t *data, unsigned len);
#define HUB_NONE 0xffffffffu
void hub_set_time(void);
uint32_t hub_get_steps(void);

/* What the hub makes of the steps, where it measures that itself from
 * the wearer's profile: distance in m and kcal since boot. */
struct hub_profile {
	uint8_t age, height_cm, weight_kg;
	bool male;
};

bool hub_has_activity(void);
bool hub_get_activity(uint32_t counts[2]);
/* The heart rate the hub logs by itself, where it does: on or off, and
 * the readings it took since the last call, oldest first. */
bool hub_has_passive(void);
uint32_t hub_get_steps_today(void);
void hub_sync_steps_today(uint32_t steps);
void hub_flush_steps(void);
/* Whether steps can be missing until hub_flush_steps is answered. */
bool hub_is_holding_steps(void);
/* How many of hub_get_steps were held back, their time is not known. */
uint32_t hub_get_late_steps(void);
bool hub_has_timepiece(void);
bool hub_has_screen(void);
bool hub_show_timepiece(void);
/* Before a reboot or power off. */
void hub_power_off(void);
unsigned hub_take_heart_log(uint32_t *times, uint8_t *bpm, unsigned max)
	__attribute__((warn_unused_result));
void hub_workout(bool running, uint32_t seconds, uint32_t distance_m, uint32_t kcal);
int hub_set_mode(unsigned code);
unsigned hub_take_passive(uint32_t *times, uint8_t *bpm, unsigned max)
	__attribute__((warn_unused_result));
void hub_set_profile(const struct hub_profile *profile);
bool hub_has_heart_rate(void);
uint32_t hub_get_heart_rate(uint8_t *status, unsigned *readings);
bool hub_take_tilt(void) __attribute__((warn_unused_result));
/* The tilts hub_take_tilt has returned so far, for another reader. */
uint32_t hub_get_tilts(void);
bool hub_has_tilt_while_awake(void);
bool hub_has_accel(void);
bool hub_has_accel_asleep(void);
bool hub_take_accel(int16_t accel[3]) __attribute__((warn_unused_result));
/* Whether the hub's own sensor finds the watch worn: 1 on the wrist, 0
 * off it, -1 without such a sensor or a reading yet. */
int hub_get_on_wrist(void);
/* Whether the heart rate sensor, while on, finds skin under it: 1 it
 * does, 0 it does not, -1 when it cannot tell. */
int hub_get_heart_contact(void);
/* The Compass app's sensors, on a hub with a magnetometer: on, the
 * heading in degrees clockwise from north (0-360) and, as the result,
 * the field's accuracy (0-3), -1 while there is none. */
bool hub_has_compass(void);
void hub_compass_set_enabled(bool enabled);
int hub_get_heading(float *degrees);

/* Degrees, m/s and m. */
struct hub_fix {
	float lat, lon, speed, accuracy;
};

bool hub_has_gps(void);
unsigned hub_take_fixes(struct hub_fix *fixes, unsigned max) __attribute__((warn_unused_result));
/* A barometer: a conversion started, false while it cannot be, and
 * the one started last in 1/4096 hPa once done; or the readings the
 * hub took on its own. */
bool hub_has_pressure(void);
bool hub_has_climbs(void);
bool hub_pressure_start(void);
bool hub_take_pressure(int32_t *pressure) __attribute__((warn_unused_result));
unsigned hub_take_climbs(struct hub_climb *climbs, unsigned max)
	__attribute__((warn_unused_result));
/* A walk going on whose steps may not be counted yet. */
bool hub_is_walking(void);
bool hub_can_power_collapse(void);
/* beluga's MCU left alone while SWD has it. */
void snshub_hold(bool on);
bool snshub_is_held(void);
void hub_power_collapse(bool down);
void hub_device_changed(struct device_state now);
void hub_power_down(bool down);
void hub_status(say_fn say);
/* A register access for the console: write_len bytes written after the bank
 * and offset, then read_len bytes read; -ENODEV without such a hub. */
int hub_raw(uint8_t bank, uint8_t offset, const uint8_t *write_buf, unsigned write_len,
	    uint8_t *read_buf, unsigned read_len);
/* The hub's own power management on or off, for the console. */
int hub_power_management(bool on);
/* A setting of the hub's driver, for the console: < 0 if it has none
 * by that name. */
int hub_option(const char *name, uint32_t value);
#endif
