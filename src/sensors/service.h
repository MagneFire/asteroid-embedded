/* Sets the hub's sensors to what all their users want. */
#ifndef SENSORS_SERVICE_H
#define SENSORS_SERVICE_H
#include <stdbool.h>
#include <stdint.h>
#include "sensors/wants.h"

/* False if the hub refused; sensors_retry asks again. */
bool sensors_want(enum sensor sensor, enum sensor_user user, bool on);
bool sensors_is_wanted_by(enum sensor sensor, enum sensor_user user);
/* Called from the hub's poll. */
void sensors_retry(uint32_t now);
bool sensors_is_settled(void);
void sensors_tilt_poll(uint32_t now);
void sensors_gps_poll(bool workout);

struct heart_pass {
	bool present;
	bool measure;
	bool workout;
	unsigned interval_min; /* 0 for no background log */
	void (*grew)(void);
	uint32_t bpm; /* filled in by sensors_heart from here on */
	unsigned readings;
	bool logging;
	bool bare; /* no skin under the sensor */
};

/* sensors_heart_apply runs after the caller handled bare. */
void sensors_heart(uint32_t now, struct heart_pass *pass);
void sensors_heart_apply(struct heart_pass *pass);
#endif
