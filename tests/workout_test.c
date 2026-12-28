/* Workouts on the host: start and stop, steps and heart rate in
 * between, a reboot while one runs, and the history of the last ones. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "sensors/hub.h"
#include "sensors/steps.h"
#include "storage/storage.h"
#include "workout.h"
#include "check.h"

static uint8_t stored[512];
static int stored_len = -2, writes;

int kv_get(const char *key, void *buf, unsigned size)
{
	if (stored_len > 0)
		memcpy(buf, stored, (unsigned)stored_len < size ? (unsigned)stored_len : size);
	return stored_len;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	memcpy(stored, val, len);
	stored_len = (int)len;
	writes++;
	return 0;
}

/* The totals so far: the distance a metre a step and a kcal every 20. */
static uint32_t total;

struct activity steps_get_activity(void)
{
	return (struct activity){ total, total, total / 20, 0 };
}

struct activity steps_calc_since(const struct activity *from)
{
	struct activity activity = steps_get_activity();
	activity.steps = activity.steps > from->steps ? activity.steps - from->steps : 0;
	activity.distance_m =
		activity.distance_m > from->distance_m ? activity.distance_m - from->distance_m : 0;
	activity.kcal = activity.kcal > from->kcal ? activity.kcal - from->kcal : 0;
	return activity;
}

static bool have_gps;
static struct hub_fix waiting[4];
static unsigned waiting_n;

bool hub_has_gps(void)
{
	return have_gps;
}

unsigned hub_take_fixes(struct hub_fix *fixes, unsigned max)
{
	unsigned n = waiting_n < max ? waiting_n : max;
	memcpy(fixes, waiting, n * sizeof *fixes);
	waiting_n -= n;
	return n;
}

static void fix(float north, float east, float accuracy, uint32_t steps)
{
	total = steps;
	waiting[waiting_n++] =
		(struct hub_fix){ 52 + north / 111195, 5 + east / 68458, 0, accuracy };
	workout_poll();
}

static void start(uint32_t rtc, uint32_t steps)
{
	total = steps;
	workout_start(rtc);
}

static void stop(uint32_t rtc, uint32_t steps)
{
	total = steps;
	workout_stop(rtc);
}

static struct workout now(uint32_t rtc, uint32_t steps)
{
	total = steps;
	return workout_get_now(rtc);
}

int main(void)
{
	workout_init();
	CHECK(!workout_is_running() && !workout_get_past(0));
	stop(100, 0);
	CHECK(writes == 0 && !workout_get_past(0));

	start(1000, 500);
	CHECK(workout_is_running() && writes == 1);
	start(1010, 600);
	CHECK(now(1000, 500).start == 1000);
	workout_heart_rate(100);
	workout_heart_rate(121);
	workout_heart_rate(0);
	workout_heart_rate(300);
	struct workout w = now(1600, 1700);
	CHECK(w.seconds == 600 && w.steps == 1200 && w.avg_bpm == 111 && w.max_bpm == 121);
	CHECK(w.distance_m == 1200 && w.kcal == 60);
	stop(1900, 2000);
	CHECK(!workout_is_running() && writes == 2);
	CHECK(workout_get_past(0) && workout_get_past(0)->seconds == 900 &&
	      workout_get_past(0)->steps == 1500);
	CHECK(workout_get_past(0)->avg_bpm == 111 && !workout_get_past(1));

	/* A reboot while one runs: it goes on, without the readings before. */
	start(5000, 10);
	workout_heart_rate(150);
	workout_init();
	CHECK(workout_is_running());
	stop(5060, 70);
	CHECK(workout_get_past(0)->steps == 60 && workout_get_past(0)->max_bpm == 0 &&
	      workout_get_past(1)->start == 1000);

	/* The hub count starting over below the start: no steps, not a wrap. */
	start(6000, 900);
	CHECK(now(6010, 5).steps == 0);
	stop(6020, 5);

	have_gps = true;
	start(8000, 1000);
	CHECK(now(8010, 1040).distance_m == 40);
	fix(0, 0, 5, 1040);
	CHECK(now(8010, 1040).distance_m == 40);
	fix(3, 0, 5, 1040);
	fix(0, 20, 30, 1040);
	CHECK(now(8020, 1040).distance_m == 40);
	fix(300, 0, 5, 1100);
	fix(300, 400, 5, 2000);
	w = now(8300, 2025);
	CHECK(w.distance_m >= 764 && w.distance_m <= 766 && w.steps == 1025);
	CHECK(now(8300, 5).distance_m >= 739 && now(8300, 5).distance_m <= 741);

	workout_init();
	CHECK(now(8400, 2100).distance_m == 1100);
	fix(300, 500, 5, 2100);
	fix(300, 600, 5, 2100);
	CHECK(now(8500, 2100).distance_m >= 1199 && now(8500, 2100).distance_m <= 1201);
	stop(8600, 2100);
	CHECK(workout_get_past(0)->distance_m >= 1199 && workout_get_past(0)->distance_m <= 1201);
	fix(900, 600, 5, 2100);
	start(9000, 0);
	CHECK(now(9010, 30).distance_m == 30);
	stop(9020, 30);
	have_gps = false;

	for (uint32_t i = 0; i < WORKOUTS + 2; i++) {
		start(10000 + i * 100, 0);
		stop(10000 + i * 100 + 10 + i, 0);
	}
	CHECK(workout_get_past(0)->seconds == 10 + WORKOUTS + 1);
	CHECK(workout_get_past(WORKOUTS - 1) && workout_get_past(WORKOUTS - 1)->seconds == 12);
	CHECK(!workout_get_past(WORKOUTS));

	printf(failures ? "workout_test: %d failures\n" : "workout_test: ok\n", failures);
	return failures != 0;
}
