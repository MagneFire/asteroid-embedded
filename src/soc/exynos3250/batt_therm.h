#ifndef BATT_THERM_H
#define BATT_THERM_H
#include <stdbool.h>
#include <stdint.h>

#define BATT_THERM_SAMPLES 6

struct batt_limit {
	bool hot, cold;
	uint8_t unread; /* good readings wanted after a failed one */
};

uint32_t batt_therm_calc_mean(const uint16_t samples[BATT_THERM_SAMPLES]);
/* A shorted or open thermistor reads as an end of the table, which stops the charge. */
int batt_therm_calc_decidegrees(uint32_t adc);
bool batt_limit_step(struct batt_limit *limit, bool read, int decidegrees);
#endif
