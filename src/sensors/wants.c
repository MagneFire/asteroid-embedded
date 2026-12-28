#include "sensors/wants.h"

void wants_set(struct wants *w, enum sensor s, enum sensor_user u, bool on)
{
	uint8_t bit = (uint8_t)(1u << u);
	w->users[s] = on ? w->users[s] | bit : w->users[s] & (uint8_t)~bit;
}

bool wants_is_on(const struct wants *w, enum sensor sensor)
{
	return w->users[sensor] != 0;
}

bool wants_has_user(const struct wants *w, enum sensor sensor, enum sensor_user user)
{
	return w->users[sensor] & 1u << user;
}

static bool as_wanted(const struct wants *w, enum sensor s)
{
	uint8_t bit = (uint8_t)(1u << s);
	return (w->known & bit) && !(w->applied & bit) == !wants_is_on(w, s);
}

bool wants_next(const struct wants *w, uint32_t now, enum sensor *s, bool *on)
{
	for (unsigned i = 0; i < SENSOR_N; i++) {
		if (as_wanted(w, i) || now - w->tried_t[i] < SENSORS_RETRY_MS)
			continue;
		*s = i;
		*on = wants_is_on(w, i);
		return true;
	}
	return false;
}

void wants_done(struct wants *w, enum sensor sensor, bool enabled, uint32_t now)
{
	uint8_t bit = (uint8_t)(1u << sensor);
	w->tried_t[sensor] = now;
	w->known |= bit;
	w->applied = enabled ? w->applied | bit : w->applied & (uint8_t)~bit;
}

void wants_failed(struct wants *w, enum sensor sensor, uint32_t now)
{
	w->tried_t[sensor] = now;
	w->known &= (uint8_t)~(1u << sensor);
}

void wants_lost(struct wants *w, uint8_t generation)
{
	w->generation = generation;
	w->known = 0;
}

bool sensors_is_tilt_wanted(struct device_state state, bool while_awake)
{
	return (!state.awake || while_awake) && !state.lent;
}

bool wants_is_settled(const struct wants *w)
{
	for (unsigned i = 0; i < SENSOR_N; i++)
		if (!as_wanted(w, i))
			return false;
	return true;
}
