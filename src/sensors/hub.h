#ifndef HUB_H
#define HUB_H
#include <stdbool.h>
#include <stdint.h>
#include "asteroid.h"

struct hub_climb;

bool hub_init(void);
void hub_poll(void);
int hub_send(const uint8_t *p, unsigned n);
#define HUB_NONE 0xffffffffu
void hub_set_time(void);
uint32_t hub_steps(void);

/* What the hub makes of the steps, where it measures that itself from
 * the wearer's profile: distance in m and kcal since boot. */
struct hub_profile {
	uint8_t age, height_cm, weight_kg;
	bool male;
};

bool hub_measures_activity(void);
bool hub_activity(uint32_t v[2]);
/* The heart rate the hub logs by itself, where it does: on or off, and
 * the readings it took since the last call, oldest first. */
bool hub_has_passive(void);
uint32_t hub_steps_today(void);
void hub_sync_steps_today(uint32_t steps);
void hub_flush_steps(void);
bool hub_has_timepiece(void);
bool hub_has_screen(void);
bool hub_timepiece(void);
/* Before a reboot or power off. */
void hub_power_off(void);
unsigned hub_heart_log(uint32_t *t, uint8_t *bpm, unsigned max);
void hub_workout(bool running, uint32_t seconds, uint32_t distance_m, uint32_t kcal);
int hub_mode(unsigned code);
void hub_passive_on(bool on);
unsigned hub_passive(uint32_t *t, uint8_t *bpm, unsigned max);
void hub_profile(const struct hub_profile *p);
bool hub_has_heart_rate(void);
void hub_heart_rate_on(bool on);
uint32_t hub_heart_rate(uint8_t *status, unsigned *readings);
bool hub_tilted(void);
/* The off-wrist state (enum off_wrist_state) as it changes, for a hub
 * that sleeps differently off the wrist. */
void hub_off_wrist(int state);
/* The tilts hub_tilted has returned so far, for another reader. */
uint32_t hub_tilts(void);
/* Tilt detection, off with the screen on as the vendor has it unless
 * the hub takes the screen; false if the hub did not take it, which
 * the hub's poll asks again. */
bool hub_tilt_on(bool on);
/* A second user of the tilts: detection is on while either wants it. */
void hub_tilt_share(bool on);

/* The screen a raise detector that tells lowers too takes into account:
 * unknown while the AP has it. */
enum {
	HUB_SCREEN_OFF,
	HUB_SCREEN_ON,
	HUB_SCREEN_UNKNOWN
};

void hub_tilt_screen(int state);
bool hub_has_tilt_screen(void);

/* The accelerometer's users: it is on while any of them wants it. */
enum hub_accel_user {
	HUB_ACCEL_OWN = 1,
	HUB_ACCEL_SHARE = 2,
	HUB_ACCEL_STILL = 4
};

void hub_accel_hold(enum hub_accel_user user, bool on);
void hub_accel_on(bool on);
void hub_accel_share(bool on);
bool hub_has_accel(void);
bool hub_accel(int16_t v[3]);
/* Whether the hub's own sensor finds the watch worn: 1 on the wrist, 0
 * off it, -1 without such a sensor or a reading yet. */
int hub_on_wrist(void);
/* Whether the heart rate sensor, while on, finds skin under it: 1 it
 * does, 0 it does not, -1 when it cannot tell. */
int hub_heart_contact(void);
/* The Compass app's sensors, on a hub with a magnetometer: on, the
 * heading in degrees clockwise from north (0-360) and, as the result,
 * the field's accuracy (0-3), -1 while there is none. */
bool hub_has_compass(void);
void hub_compass_on(bool on);
int hub_heading(float *degrees);
/* A barometer: a conversion started, false while it cannot be, and
 * the one started last in 1/4096 hPa once done; or the readings the
 * hub took on its own. */
bool hub_has_pressure(void);
bool hub_has_climbs(void);
bool hub_pressure_start(void);
bool hub_pressure(int32_t *p);
unsigned hub_climbs(struct hub_climb *c, unsigned max);
/* A walk going on whose steps may not be counted yet. */
bool hub_walking(void);
bool hub_can_sleep(void);
/* beluga-ap's MCU left alone while SWD has it. */
void snshub_hold(bool on);
bool snshub_held(void);
void hub_sleep(bool asleep);
void hub_asleep(bool asleep);
void hub_power_down(bool down);
void hub_screen(bool on);
void hub_status(say_fn say);
/* A register access for the console: wn bytes written after the bank
 * and offset, then rn bytes read; -1 without such a hub. */
int hub_raw(uint8_t bank, uint8_t offset, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn);
/* The hub's own power management on or off, for the console. */
int hub_power_management(bool on);
/* A setting of the hub's driver, for the console: < 0 if it has none
 * by that name. */
int hub_option(const char *name, uint32_t v);
#endif
