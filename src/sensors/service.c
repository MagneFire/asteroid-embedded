#include "asteroid.h"
#include "sensors/service.h"

#define HUB(fn) (board->hub && board->hub->fn)

static struct wants w = WANTS_INIT;

static bool hub_set(enum sensor s, bool on)
{
	switch (s) {
	case SENSOR_TILT:
		return !HUB(tilt_on) || board->hub->tilt_on(on);
	case SENSOR_ACCEL:
		if (HUB(accel_on))
			board->hub->accel_on(on);
		return true;
	default:
		return true;
	}
}

static bool apply(enum sensor s, uint32_t now)
{
	bool on = wants_on(&w, s), taken = hub_set(s, on);
	wants_done(&w, s, on, taken, now);
	return taken;
}

bool sensors_want(enum sensor s, enum sensor_user u, bool on)
{
	wants_set(&w, s, u, on);
	return apply(s, time_ms());
}

bool sensors_wanted_by(enum sensor s, enum sensor_user u)
{
	return wants_by(&w, s, u);
}

void sensors_retry(uint32_t now)
{
	enum sensor s;
	bool on;
	if (wants_next(&w, now, &s, &on))
		apply(s, time_ms());
}

bool sensors_settled(void)
{
	return wants_settled(&w);
}
