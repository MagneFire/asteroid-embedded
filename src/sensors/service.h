/* Sets the hub's sensors to what all their users want. */
#ifndef SENSORS_SERVICE_H
#define SENSORS_SERVICE_H
#include <stdbool.h>
#include <stdint.h>
#include "sensors/wants.h"

/* False if the hub refused; sensors_retry asks again. */
bool sensors_want(enum sensor s, enum sensor_user u, bool on);
bool sensors_wanted_by(enum sensor s, enum sensor_user u);
/* Called from the hub's poll. */
void sensors_retry(uint32_t now);
bool sensors_settled(void);
void sensors_tilt_poll(uint32_t now);
#endif
