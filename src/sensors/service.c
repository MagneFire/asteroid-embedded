#include "asteroid.h"
#include "board/board.h"
#include "hrlog.h"
#include "power_policy.h"
#include "settings.h"
#include "sensors/hub.h"
#include "sensors/service.h"

#define HUB(fn) (board->hub && board->hub->fn)

static struct wants wants = WANTS_INIT;

static bool hub_set(enum sensor s, bool on)
{
	if (HUB(set_sensor))
		return board->hub->set_sensor(s, on);
	switch (s) {
	case SENSOR_TILT:
		return !HUB(tilt_set_enabled) || board->hub->tilt_set_enabled(on);
	case SENSOR_ACCEL:
		if (HUB(accel_set_enabled))
			board->hub->accel_set_enabled(on);
		return true;
	case SENSOR_HEART:
		if (HUB(heart_rate_set_enabled))
			board->hub->heart_rate_set_enabled(on);
		return true;
	case SENSOR_HEART_PASSIVE:
		if (HUB(passive_set_enabled))
			board->hub->passive_set_enabled(on);
		return true;
	case SENSOR_GPS:
		return !HUB(gps_set_enabled) || board->hub->gps_set_enabled(on);
	default:
		return true;
	}
}

static bool apply(enum sensor s, uint32_t now)
{
	bool wanted = wants_is_on(&wants, s), taken = hub_set(s, wanted);
	if (taken)
		wants_done(&wants, s, wanted, now);
	else
		wants_failed(&wants, s, now);
	return taken;
}

bool sensors_want(enum sensor s, enum sensor_user u, bool on)
{
	wants_set(&wants, s, u, on);
	return apply(s, time_ms());
}

bool sensors_is_wanted_by(enum sensor sensor, enum sensor_user user)
{
	return wants_has_user(&wants, sensor, user);
}

void sensors_retry(uint32_t now)
{
	enum sensor s;
	bool on;
	if (HUB(generation) && board->hub->generation() != wants.generation)
		wants_lost(&wants, board->hub->generation());
	if (wants_next(&wants, now, &s, &on))
		apply(s, time_ms());
}

void sensors_tilt_poll(uint32_t now)
{
	static int tilt_on = -1;
	bool want = setting_get(SETTING_TILT) != TILT_OFF &&
		    sensors_is_tilt_wanted(device_get_state(), hub_has_tilt_while_awake());
	if (want != tilt_on) {
		sensors_want(SENSOR_TILT, SENSOR_USER_BACKGROUND, want);
		tilt_on = want;
	}
}

void sensors_gps_poll(bool workout)
{
	if (workout != sensors_is_wanted_by(SENSOR_GPS, SENSOR_USER_WORKOUT))
		sensors_want(SENSOR_GPS, SENSOR_USER_WORKOUT, workout);
}

static bool was_logging;

static void grew(const struct heart_pass *p)
{
	if (p->grew)
		p->grew();
}

void sensors_heart(uint32_t now, struct heart_pass *p)
{
	unsigned readings = 0;
	uint32_t bpm = hub_get_heart_rate(NULL, &readings);
	p->bpm = bpm = bpm == HUB_NONE ? 0 : bpm;
	p->readings = readings;
	/* The Heart Rate app waits for the second reading too, so the log keeps that one. */
	bool passive = p->present && hub_has_passive();
	unsigned interval = p->interval_min;
	if (passive) {
		uint32_t t[8];
		uint8_t b[8];
		unsigned n;
		wants_set(&wants, SENSOR_HEART_PASSIVE, SENSOR_USER_BACKGROUND, interval > 0);
		apply(SENSOR_HEART_PASSIVE, time_ms());
		while ((n = hub_take_passive(t, b, ARRAY_SIZE(t)))) {
			hrlog_add(t, b, n);
			grew(p);
		}
	}
	/* The hub measured every 30 s, so space its readings as the setting asks. */
	if (p->present) {
		uint32_t t[8], keep_t[8], gap = setting_get(SETTING_HR_INTERVAL) * 60;
		uint8_t b[8], keep_b[8];
		unsigned n;
		while ((n = hub_take_heart_log(t, b, ARRAY_SIZE(t)))) {
			unsigned k = 0;
			for (unsigned i = 0; i < n; i++)
				if (gap && t[i] >= hrlog_get_last() + gap &&
				    (!k || t[i] >= keep_t[k - 1] + gap)) {
					keep_t[k] = t[i];
					keep_b[k++] = b[i];
				}
			hrlog_add(keep_t, keep_b, k);
			if (k)
				grew(p);
		}
	}
	p->bare = false;
	p->logging = p->present && !passive &&
		     hrlog_poll(now, rtc_read(), interval, readings >= 2 ? bpm : 0,
				hub_get_heart_contact(), &p->bare);
}

void sensors_heart_apply(struct heart_pass *p)
{
	if (was_logging && !p->logging)
		grew(p);
	was_logging = p->logging;
	wants_set(&wants, SENSOR_HEART, SENSOR_USER_APP, p->measure);
	wants_set(&wants, SENSOR_HEART, SENSOR_USER_BACKGROUND, p->logging);
	wants_set(&wants, SENSOR_HEART, SENSOR_USER_WORKOUT, p->workout);
	apply(SENSOR_HEART, time_ms());
}

bool sensors_is_settled(void)
{
	return wants_is_settled(&wants);
}
