/* Steps today and on the days before. The sensor hub counts from its own
 * reset, which happens at every boot, so the count is kept as a running
 * total on top of the total saved before, and a count that goes down is
 * a hub that started over; the day starts over at midnight of the
 * clock's local time, whatever the hub makes of midnight. The totals are
 * saved in the key-value store when they changed and the watch goes to
 * sleep, or the day changes; nothing is counted or saved before
 * steps_init has loaded them. Each day that ends goes into a ring of the
 * last STEPS_DAYS, and the days the watch missed, off or with the clock
 * set ahead, count as none. A hub that measures the distance and
 * calories from the wearer's profile has them kept the same way, today's
 * alone; otherwise the distance is worked out from the steps. The
 * calories always come from the distance: the hub counts arm movement at
 * a desk as activity. Floors climbed are kept as the steps, today's
 * alone. */
#include <string.h>
#include "asteroid.h"
#include "fitness.h"
#include "hub.h"
#include "settings.h"
#include "steps.h"
#include "storage/storage.h"

#define KV_STEPS "steps"
#define KV_DAYS  "steps.days"

/* As the steps were first saved, then with the hub's distance and
 * calories, then with the floors. */
#define SAVED_V1 12
#define SAVED_V2 28
#define SAVED_V3 36

/* 120 m/min, where Pebble switches to running. */
#define RUN_WINDOW_S 10
#define RUN_MM_PER_S 2000

static struct saved {
	uint32_t total, day, day_start;
	uint32_t measured[2], measured_start[2];
	uint32_t floors, floors_start;
	uint32_t run_m, run_start;
} saved, now_state;

/* steps[d % STEPS_DAYS] is day d, for the STEPS_DAYS days up to last. */
static struct days {
	uint32_t last;
	uint32_t steps[STEPS_DAYS];
} days;

static uint32_t last = HUB_NONE, last_late, measured_base[2];
static bool measured_based;
static bool ready, changed;
static uint32_t window_steps, window_start, window_prev;

/* A hub that keeps steps today itself (catfish) also counts while the
 * watch is off. Its count is taken once after a boot on the same day as
 * the last save, and only the steps it has above ours: from another day
 * it can be one the hub never saw end, and what it saved can lag ours.
 * From then on its LCD gets ours whenever the two differ, as the hub
 * drops the first steps it counts after it starts. */
static void end_day(uint32_t day);
static uint32_t boot_day;
static bool hub_today_read;

static void take_hub_today(uint32_t day)
{
	uint32_t hub_today = hub_get_steps_today();
	if (hub_today_read || hub_today == HUB_NONE)
		return;
	hub_today_read = true;
	if (day == boot_day && day == now_state.day && hub_today > steps_get_today()) {
		now_state.total += hub_today - steps_get_today();
		changed = true;
	}
}

void steps_init(void)
{
	int n = kv_get(KV_STEPS, &saved, sizeof saved);
	if (n == SAVED_V1 || n == SAVED_V2 || n == SAVED_V3)
		memset((uint8_t *)&saved + n, 0, sizeof saved - n);
	else if (n != (int)sizeof saved)
		saved = (struct saved){ .day = rtc_read() / SECS_PER_DAY };
	now_state = saved;
	if (kv_get(KV_DAYS, &days, sizeof days) != (int)sizeof days)
		days = (struct days){ .last = saved.day - 1 };
	last = HUB_NONE;
	window_steps = 0;
	measured_based = changed = hub_today_read = false;
	ready = true;
	/* The steps since this boot are today's. */
	uint32_t day = rtc_read() / SECS_PER_DAY;
	boot_day = day == saved.day ? day : HUB_NONE;
	if (day != saved.day)
		end_day(day);
	log_printf("steps: %lu today, %lu in total\n", steps_get_today(), now_state.total);
}

static void end_day(uint32_t day)
{
	uint32_t ended = now_state.day;
	if (day > ended) {
		uint32_t from = ended > days.last ? days.last + 1 : ended;
		if (day - from > STEPS_DAYS)
			from = day - STEPS_DAYS;
		for (uint32_t d = from; d < day; d++)
			days.steps[d % STEPS_DAYS] =
				d == ended ? now_state.total - now_state.day_start : 0;
		days.last = day - 1;
		kv_set(KV_DAYS, &days, sizeof days);
	}
	now_state.day = day;
	now_state.day_start = now_state.total;
	for (unsigned i = 0; i < 2; i++)
		now_state.measured_start[i] = now_state.measured[i];
	now_state.floors_start = now_state.floors;
	now_state.run_start = now_state.run_m;
	steps_save();
}

static void time_run(uint32_t add, bool counting)
{
	uint32_t t = rtc_read();
	if (!counting || t < window_prev) {
		window_steps = 0;
	} else if (window_steps || add) {
		if (!window_steps)
			window_start = window_prev;
		window_steps += add;
		uint32_t dt = t - window_start;
		if (dt >= RUN_WINDOW_S) {
			uint32_t distance_m =
				fitness_calc_distance_m(window_steps, setting_get(SETTING_HEIGHT));
			if ((uint64_t)window_steps * 2 <= (uint64_t)dt * 9 &&
			    distance_m * 1000 / dt >= RUN_MM_PER_S) {
				now_state.run_m += distance_m;
				changed = true;
			}
			window_steps = 0;
		}
	}
	window_prev = t;
}

bool steps_poll(void)
{
	if (!ready)
		return false;
	uint32_t count = hub_get_steps(), day = rtc_read() / SECS_PER_DAY,
		 today = steps_get_today(), measured[2];
	struct activity before = steps_get_activity_today();
	hub_set_profile(&(struct hub_profile){
		(uint8_t)setting_get(SETTING_AGE), (uint8_t)setting_get(SETTING_HEIGHT),
		(uint8_t)setting_get(SETTING_WEIGHT), setting_get(SETTING_MALE) });
	if (hub_get_activity(measured)) {
		if (!measured_based) {
			for (unsigned i = 0; i < 2; i++)
				measured_base[i] = saved.measured[i];
			measured_based = true;
		}
		for (unsigned i = 0; i < 2; i++)
			if (measured_base[i] + measured[i] != now_state.measured[i]) {
				now_state.measured[i] = measured_base[i] + measured[i];
				changed = true;
			}
	}
	if (count != HUB_NONE) {
		bool counting = last != HUB_NONE && count >= last;
		uint32_t add = counting ? count - last : count;
		uint32_t late = hub_get_late_steps();
		last = count;
		time_run(counting ? add - (late - last_late) : 0, counting);
		last_late = late;
		if (add) {
			now_state.total += add;
			changed = true;
		}
	}
	take_hub_today(day);
	bool new_day = day != now_state.day;
	if (new_day)
		end_day(day);
	if (hub_today_read && hub_get_steps_today() != steps_get_today())
		hub_sync_steps_today(steps_get_today());
	if (new_day)
		return true;
	struct activity after = steps_get_activity_today();
	return steps_get_today() != today || after.distance_m != before.distance_m ||
	       after.kcal != before.kcal;
}

void steps_save(void)
{
	if (!ready || (!changed && now_state.day == saved.day))
		return;
	if (!kv_set(KV_STEPS, &now_state, sizeof now_state)) {
		saved = now_state;
		changed = false;
	}
}

void steps_floors(uint32_t n)
{
	if (!ready)
		return;
	now_state.floors += n;
	changed = true;
}

uint32_t steps_get_floors_today(void)
{
	return now_state.floors - now_state.floors_start;
}

uint32_t steps_get_today(void)
{
	return now_state.total - now_state.day_start;
}

struct activity steps_get_activity(void)
{
	return (struct activity){ now_state.total, now_state.measured[0], now_state.measured[1],
				  now_state.run_m };
}

struct activity steps_calc_since(const struct activity *from)
{
	struct activity activity = steps_get_activity();
	activity.steps = activity.steps > from->steps ? activity.steps - from->steps : 0;
	if (hub_has_activity())
		activity.distance_m = activity.distance_m > from->distance_m ?
					      activity.distance_m - from->distance_m :
					      0;
	else
		activity.distance_m =
			fitness_calc_distance_m(activity.steps, setting_get(SETTING_HEIGHT));
	uint32_t run = activity.run_m > from->run_m ? activity.run_m - from->run_m : 0;
	activity.run_m = run < activity.distance_m ? run : activity.distance_m;
	activity.kcal = fitness_calc_kcal(activity.distance_m + activity.run_m,
					  setting_get(SETTING_WEIGHT));
	return activity;
}

struct activity steps_get_activity_today(void)
{
	return steps_calc_since(
		&(struct activity){ now_state.day_start, now_state.measured_start[0],
				    now_state.measured_start[1], now_state.run_start });
}

uint32_t steps_get_day(unsigned ago)
{
	if (!ago)
		return steps_get_today();
	if (ago > now_state.day)
		return 0;
	uint32_t d = now_state.day - ago;
	if (d > days.last || days.last - d >= STEPS_DAYS)
		return 0;
	return days.steps[d % STEPS_DAYS];
}

/* A few seconds late, as the timer and the clock drift apart. */
uint32_t steps_get_next_ms(void)
{
	return (SECS_PER_DAY - rtc_read() % SECS_PER_DAY + 5) * 1000;
}
