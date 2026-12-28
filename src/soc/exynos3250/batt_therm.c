#include "batt_therm.h"

#define HOT_STOP    600
#define HOT_RESUME  460
#define COLD_STOP   (-30)
#define COLD_RESUME 0

/* The step back at 60 C belongs there. */
static const struct {
	uint16_t adc;
	int16_t temp;
} ntc[] = {
	{ 196, 800 },   { 221, 750 },   { 259, 700 },   { 309, 650 },  { 327, 630 },  { 350, 610 },
	{ 346, 600 },   { 459, 530 },   { 498, 480 },   { 648, 400 },  { 846, 300 },  { 1076, 200 },
	{ 1305, 100 },  { 1541, 0 },    { 1594, -30 },  { 1630, -50 }, { 1661, -70 }, { 1692, -90 },
	{ 1718, -110 }, { 1770, -150 }, { 1835, -200 },
};

#define NTC_N (sizeof ntc / sizeof ntc[0])

uint32_t batt_therm_calc_mean(const uint16_t samples[BATT_THERM_SAMPLES])
{
	uint32_t lowest = samples[0], highest = samples[0], sum = 0;
	for (unsigned i = 0; i < BATT_THERM_SAMPLES; i++) {
		lowest = samples[i] < lowest ? samples[i] : lowest;
		highest = samples[i] > highest ? samples[i] : highest;
		sum += samples[i];
	}
	return (sum - lowest - highest) / (BATT_THERM_SAMPLES - 2);
}

int batt_therm_calc_decidegrees(uint32_t adc)
{
	if (adc <= ntc[0].adc)
		return ntc[0].temp;
	for (unsigned i = 1; i < NTC_N; i++)
		if (adc <= ntc[i].adc)
			return ntc[i - 1].temp + (ntc[i].temp - ntc[i - 1].temp) *
							 ((int)adc - ntc[i - 1].adc) /
							 (ntc[i].adc - ntc[i - 1].adc);
	return ntc[NTC_N - 1].temp;
}

bool batt_limit_step(struct batt_limit *l, bool read, int decidegrees)
{
	if (!read)
		l->unread = 2;
	else if (l->unread)
		l->unread--;
	if (read && decidegrees >= HOT_STOP) {
		l->hot = true;
		l->cold = false;
	} else if (read && decidegrees <= COLD_STOP) {
		l->cold = true;
		l->hot = false;
	} else if (read && decidegrees >= COLD_RESUME && decidegrees <= HOT_RESUME) {
		l->hot = l->cold = false;
	}
	return l->hot || l->cold || l->unread;
}
