#ifndef STEPS_H
#define STEPS_H
#include <stdint.h>
#include <stdbool.h>

#define STEPS_DAYS 30

void steps_init(void);
/* True when the steps today or the day changed. */
bool steps_poll(void);
void steps_save(void);
uint32_t steps_get_today(void);

/* Steps with the distance in m and the kcal they come to. */
struct activity {
	uint32_t steps, distance_m, kcal, run_m;
};
/* The totals since the first boot, for counting from a moment on, and
 * what has been done since such a moment, or today. */
struct activity steps_get_activity(void);
struct activity steps_calc_since(const struct activity *from);
struct activity steps_get_activity_today(void);
/* Floors climbed, added as they are counted, and today's. */
void steps_floors(uint32_t floors);
uint32_t steps_get_floors_today(void);
/* The steps `ago` days before today, 0 for today. */
uint32_t steps_get_day(unsigned ago);
/* Until just after the next midnight, at most an hour, so a clock set
 * meanwhile is seen. */
uint32_t steps_get_next_ms(void);
#endif
