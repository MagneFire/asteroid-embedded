/* Workouts: one at a time, from start to stop, with the steps counted
 * meanwhile and what they come to and the heart rate readings it got. The running one is
 * saved when it starts, so a reboot does not end it; its heart rate is
 * kept in memory only. The last WORKOUTS that ended are kept, newest
 * first. */
#include <string.h>
#include "asteroid.h"
#include "sensors/fmath.h"
#include "sensors/hub.h"
#include "sensors/steps.h"
#include "storage/storage.h"
#include <stddef.h>
#include "workout.h"

#define KV_WORKOUTS  "workouts"
#define FIX_MIN_M    5
#define M_PER_DEGREE 111195.f

static struct saved {
	uint32_t start;
	struct activity from;
	bool running;
	uint8_t count;
	uint16_t reserved;
	struct workout past[WORKOUTS];
} saved;

static uint32_t bpm_sum, bpm_n, bpm_max;

static struct {
	bool have;
	float lat, lon;
	uint32_t steps_m;
} anchor;

static uint32_t before_m;
static float track_m;

static void reset(void)
{
	bpm_sum = bpm_n = bpm_max = 0;
	anchor.have = false;
	before_m = 0;
	track_m = 0;
}

void workout_init(void)
{
	int n = kv_get(KV_WORKOUTS, &saved, sizeof saved);
	if (n == (int)(sizeof saved - sizeof saved.from.run_m)) {
		uint8_t *tail = (uint8_t *)&saved.from.run_m;
		memmove(tail + sizeof saved.from.run_m, tail,
			(size_t)n - offsetof(struct saved, from.run_m));
		saved.from.run_m = 0;
	} else if (n != (int)sizeof saved) {
		memset(&saved, 0, sizeof saved);
	}
	reset();
}

bool workout_is_running(void)
{
	return saved.running;
}

void workout_start(uint32_t rtc)
{
	if (saved.running)
		return;
	saved.running = true;
	saved.start = rtc;
	saved.from = steps_get_activity();
	reset();
	kv_set(KV_WORKOUTS, &saved, sizeof saved);
}

void workout_heart_rate(uint32_t bpm)
{
	if (!saved.running || !bpm || bpm > 255)
		return;
	bpm_sum += bpm;
	bpm_n++;
	if (bpm > bpm_max)
		bpm_max = bpm;
}

static void workout_fix(const struct hub_fix *fix)
{
	if (!saved.running || !(fix->lat >= -90.f && fix->lat <= 90.f) ||
	    !(fix->lon >= -180.f && fix->lon <= 180.f) ||
	    !(fix->accuracy >= 0.f && fix->accuracy <= 1e6f))
		return;
	uint32_t steps_m = steps_calc_since(&saved.from).distance_m;
	if (anchor.have) {
		float mid = (fix->lat + anchor.lat) / 2 * (FM_PI / 180);
		float north = (fix->lat - anchor.lat) * M_PER_DEGREE;
		float east = (fix->lon - anchor.lon) * M_PER_DEGREE * fm_cos(mid);
		float m = fm_sqrt(north * north + east * east);
		if (!(m >= FIX_MIN_M && m >= fix->accuracy))
			return;
		track_m += m;
	} else {
		before_m = steps_m;
	}
	anchor.have = true;
	anchor.lat = fix->lat;
	anchor.lon = fix->lon;
	anchor.steps_m = steps_m;
}

void workout_poll(void)
{
	struct hub_fix f[8];
	unsigned n;
	if (!hub_has_gps())
		return;
	while ((n = hub_take_fixes(f, ARRAY_SIZE(f))))
		for (unsigned i = 0; i < n; i++)
			workout_fix(&f[i]);
}

struct workout workout_get_now(uint32_t rtc)
{
	struct activity done = steps_calc_since(&saved.from);
	if (anchor.have) {
		uint32_t since =
			done.distance_m > anchor.steps_m ? done.distance_m - anchor.steps_m : 0;
		uint32_t gps_m = !(track_m >= 0.f)       ? 0 :
				 track_m >= 4294967040.f ? 0xffffff00u :
							   (uint32_t)(track_m + 0.5f);
		done.distance_m = before_m + gps_m + since;
	}
	return (struct workout){
		.start = saved.start,
		.seconds = rtc > saved.start ? rtc - saved.start : 0,
		.steps = done.steps,
		.distance_m = done.distance_m,
		.kcal = done.kcal,
		.avg_bpm = bpm_n ? (uint8_t)((bpm_sum + bpm_n / 2) / bpm_n) : 0,
		.max_bpm = (uint8_t)bpm_max,
	};
}

void workout_stop(uint32_t rtc)
{
	if (!saved.running)
		return;
	memmove(&saved.past[1], &saved.past[0], sizeof saved.past[0] * (WORKOUTS - 1));
	saved.past[0] = workout_get_now(rtc);
	if (saved.count < WORKOUTS)
		saved.count++;
	saved.running = false;
	kv_set(KV_WORKOUTS, &saved, sizeof saved);
}

const struct workout *workout_get_past(unsigned i)
{
	return i < saved.count ? &saved.past[i] : NULL;
}
