#ifndef CIVIL_H
#define CIVIL_H
#include <stdint.h>

struct civil {
	uint32_t year, month, day, weekday, hour, minute, second;
};

void civil_from_epoch(uint32_t secs, struct civil *civil);
uint32_t epoch_from_civil(const struct civil *civil);
#endif
