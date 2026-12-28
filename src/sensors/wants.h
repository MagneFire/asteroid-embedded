/* Which sensors are wanted and set, no hardware involved. */
#ifndef WANTS_H
#define WANTS_H
#include <stdbool.h>
#include <stdint.h>
#include "device_state.h"

enum sensor {
	SENSOR_TILT,
	SENSOR_ACCEL,
	SENSOR_HEART,
	SENSOR_HEART_PASSIVE, /* the hub's own ring, M4 */
	SENSOR_GPS,
	SENSOR_N
};

enum sensor_user {
	SENSOR_USER_APP,
	SENSOR_USER_BACKGROUND,
	SENSOR_USER_AP,
	SENSOR_USER_STILL, /* the off-wrist probe */
	SENSOR_USER_WORKOUT,
	SENSOR_USER_N
};

#define SENSORS_RETRY_MS 1000
#define WANTS_ALL        ((uint8_t)((1u << SENSOR_N) - 1))

struct wants {
	uint8_t users[SENSOR_N];
	uint8_t applied; /* what the hub was last set to */
	uint8_t known;   /* whether applied is valid */
	uint8_t generation;
	uint32_t tried_t[SENSOR_N];
};

#define WANTS_INIT { .known = WANTS_ALL }

void wants_set(struct wants *wants, enum sensor sensor, enum sensor_user user, bool on);
bool wants_is_on(const struct wants *wants, enum sensor sensor);
bool wants_has_user(const struct wants *wants, enum sensor sensor, enum sensor_user user);
/* False when nothing is due. */
bool wants_next(const struct wants *wants, uint32_t now, enum sensor *sensor, bool *on);
void wants_done(struct wants *wants, enum sensor sensor, bool enabled, uint32_t now);
void wants_failed(struct wants *wants, enum sensor sensor, uint32_t now);
/* After a hub restart. */
void wants_lost(struct wants *wants, uint8_t generation);
bool wants_is_settled(const struct wants *wants);
bool sensors_is_tilt_wanted(struct device_state state, bool while_awake);
#endif
