#include "asteroid.h"
#include <string.h>
#include "off_wrist.h"

/* A reference shorter than this, in the sensor's counts, is measured
 * against this length instead, so a zero one does not divide by 0. */
#define REF_FLOOR 64

void off_wrist_init(struct off_wrist *s, uint32_t now)
{
	*s = (struct off_wrist){ .still_t = now, .sensor_worn = -1 };
}

static void activate(struct off_wrist *wrist, uint32_t now)
{
	wrist->still_t = now;
	wrist->state = OFF_WRIST_ACTIVE;
	wrist->cause = NULL;
	wrist->no_contact = false;
}

void off_wrist_activity(struct off_wrist *wrist, uint32_t now)
{
	if (!wrist->charging)
		activate(wrist, now);
}

/* The time since, 0 for one a little ahead of now: a cause can be fed
 * in with a later clock than the pass's. */
static uint32_t since(uint32_t t, uint32_t now)
{
	return (int32_t)(now - t) < 0 ? 0 : now - t;
}

bool off_wrist_is_hw_off(const struct off_wrist *wrist, uint32_t now)
{
	return wrist->sensor_worn == 0 && since(wrist->hw_t, now) >= OFF_WRIST_HW_MS;
}

static uint32_t left(uint32_t t, uint32_t ms, uint32_t now)
{
	uint32_t gone = since(t, now);
	return gone >= ms ? 1 : ms - gone;
}

/* A movement, which the wear sensor overrules once it finds the watch
 * off. */
void off_wrist_motion(struct off_wrist *wrist, uint32_t now)
{
	if (!off_wrist_is_hw_off(wrist, now))
		off_wrist_activity(wrist, now);
}

/* A step overrules the wear sensor: nothing off the wrist walks. */
void off_wrist_steps(struct off_wrist *s, uint32_t steps, uint32_t now)
{
	if (steps == UINT32_MAX)
		return;
	if (s->have_steps && steps != s->steps) {
		if (s->sensor_worn == 0)
			s->hw_t = now;
		off_wrist_activity(s, now);
	}
	s->steps = steps;
	s->have_steps = true;
}

static uint32_t isqrt(uint64_t v)
{
	uint64_t r = 0, bit = 1ull << 62;
	while (bit > v)
		bit >>= 2;
	while (bit) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)r;
}

/* Measured from the last sample that moved, not the one before, so a
 * slow drift adds up to a movement too. */
bool off_wrist_accel(struct off_wrist *s, const int16_t v[3], uint32_t now)
{
	uint64_t len2 = 0, d2 = 0;
	for (unsigned i = 0; i < 3; i++) {
		int64_t r = s->ref[i], d = (int64_t)v[i] - r;
		len2 += (uint64_t)(r * r);
		d2 += (uint64_t)(d * d);
		s->last[i] = v[i];
	}
	if (len2 < REF_FLOOR * REF_FLOOR)
		len2 = REF_FLOOR * REF_FLOOR;
	s->moved_pm = s->have_ref ? isqrt(d2 * 1000000 / len2) : 0;
	bool moved = s->have_ref && s->moved_pm > OFF_WRIST_MOVED_PM;
	if (moved || !s->have_ref) {
		for (unsigned i = 0; i < 3; i++)
			s->ref[i] = v[i];
		s->have_ref = true;
	}
	if (moved)
		off_wrist_motion(s, now);
	return moved;
}

void off_wrist_hw(struct off_wrist *s, int on_wrist, uint32_t now)
{
	if (on_wrist == 1 && s->sensor_worn != 1)
		off_wrist_activity(s, now);
	if (on_wrist == 0 && s->sensor_worn != 0)
		s->hw_t = now;
	s->sensor_worn = on_wrist < 0 ? -1 : on_wrist > 0;
}

void off_wrist_no_contact(struct off_wrist *s, uint32_t now)
{
	s->no_contact = true;
}

static uint32_t idle_after(const struct off_wrist *s, uint32_t idle_ms)
{
	return s->no_contact && idle_ms > OFF_WRIST_NO_CONTACT_MS ? OFF_WRIST_NO_CONTACT_MS :
								    idle_ms;
}

static const char *off_cause(const struct off_wrist *wrist, uint32_t still, uint32_t idle_ms)
{
	if (wrist->sensor_worn == 1 || still >= idle_ms)
		return "still";
	return still >= idle_after(wrist, idle_ms) ? "no contact" : "wear sensor";
}

static uint32_t state_next_ms(const struct off_wrist *wrist, uint32_t now, uint32_t idle_ms,
			      uint32_t deep_ms)
{
	if (wrist->state == OFF_WRIST_DEEP)
		return UINT32_MAX;
	if (wrist->sensor_worn == 1)
		return wrist->state == OFF_WRIST_ACTIVE ? left(wrist->still_t, deep_ms, now) :
							  UINT32_MAX;
	uint32_t next = left(wrist->still_t,
			     wrist->state == OFF_WRIST_IDLE ? deep_ms : idle_after(wrist, idle_ms),
			     now);
	if (wrist->state == OFF_WRIST_ACTIVE && wrist->sensor_worn == 0) {
		uint32_t hw_ms = left(wrist->hw_t, OFF_WRIST_HW_MS, now);
		if (hw_ms < next)
			next = hw_ms;
	}
	return next;
}

static bool steps_asked(const struct off_wrist *wrist, uint32_t now)
{
	return wrist->steps_asked && now - wrist->steps_asked_t < 2 * OFF_WRIST_STEPS_MS;
}

static bool steps_known(const struct off_wrist *wrist, uint32_t now)
{
	return !wrist->steps_held ||
	       (steps_asked(wrist, now) && now - wrist->steps_asked_t >= OFF_WRIST_STEPS_MS);
}

bool off_wrist_take_ask_steps(struct off_wrist *wrist)
{
	bool ask = wrist->ask_steps;
	wrist->ask_steps = false;
	return ask;
}

/* A shorter deep time, as the console sets it, applies here too. */
static uint32_t charge_deep(uint32_t deep_ms)
{
	return deep_ms < OFF_WRIST_CHARGE_MS ? deep_ms : OFF_WRIST_CHARGE_MS;
}

static void charger_edge(struct off_wrist *wrist, bool charging, uint32_t now)
{
	if (charging == wrist->charging)
		return;
	wrist->charging = charging;
	wrist->charge_t = now;
	/* What the wear sensor read on the charger does not count. */
	wrist->hw_t = now;
	activate(wrist, now);
}

/* Deep once, it stays that past the clock's wrap, unless a computer
 * shows up. */
static enum off_wrist_state charger_step(struct off_wrist *wrist, uint32_t now, uint32_t deep_ms)
{
	if (wrist->usb_host)
		wrist->charge_t = now;
	bool deep = !wrist->usb_host && (wrist->state == OFF_WRIST_DEEP ||
					 since(wrist->charge_t, now) >= charge_deep(deep_ms));
	wrist->cause = "charger";
	return wrist->state = deep ? OFF_WRIST_DEEP : OFF_WRIST_IDLE;
}

static void workout_step(struct off_wrist *wrist, uint32_t now)
{
	if (!wrist->workout) {
		wrist->workout_t = now;
		wrist->workout_over = false;
	} else if (since(wrist->workout_t, now) >= OFF_WRIST_WORKOUT_MS) {
		wrist->workout_over = true;
	}
}

bool off_wrist_is_held_by_workout(const struct off_wrist *wrist)
{
	return wrist->workout && !wrist->workout_over && !wrist->charging;
}

/* Only activity brings the state down, so a still time past the clock's
 * wrap does not end a deep one. A deep time before the idle one is the
 * idle one. */
enum off_wrist_state off_wrist_step(struct off_wrist *wrist, const struct off_wrist_input *input,
				    uint32_t now)
{
	uint32_t idle_ms = input->idle_ms, deep_ms = input->deep_ms;
	charger_edge(wrist, input->charging, now);
	workout_step(wrist, now);
	if (!input->enabled || input->awake || (wrist->no_sensor && !input->charging) ||
	    off_wrist_is_held_by_workout(wrist)) {
		wrist->charge_t = now;
		activate(wrist, now);
		return wrist->state;
	}
	if (input->charging)
		return charger_step(wrist, now, deep_ms);
	if (deep_ms < idle_ms)
		deep_ms = idle_ms;
	uint32_t still = since(wrist->still_t, now);
	enum off_wrist_state want;
	if (wrist->sensor_worn == 1) {
		want = still >= deep_ms ? OFF_WRIST_IDLE : OFF_WRIST_ACTIVE;
	} else {
		want = still >= deep_ms                    ? OFF_WRIST_DEEP :
		       still >= idle_after(wrist, idle_ms) ? OFF_WRIST_IDLE :
							     OFF_WRIST_ACTIVE;
		if (want < OFF_WRIST_IDLE && off_wrist_is_hw_off(wrist, now))
			want = OFF_WRIST_IDLE;
	}
	if (want > wrist->state && steps_known(wrist, now)) {
		if (wrist->state == OFF_WRIST_ACTIVE) {
			wrist->cause = off_cause(wrist, still, idle_ms);
			wrist->idle_t = now;
		}
		wrist->state = want;
	}
	if (wrist->steps_held && !steps_asked(wrist, now) &&
	    state_next_ms(wrist, now, idle_ms, deep_ms) <= OFF_WRIST_STEPS_MS) {
		wrist->ask_steps = wrist->steps_asked = true;
		wrist->steps_asked_t = now;
	}
	return wrist->state;
}

uint32_t off_wrist_get_next_ms(const struct off_wrist *wrist, const struct off_wrist_input *input,
			       uint32_t now)
{
	uint32_t idle_ms = input->idle_ms, deep_ms = input->deep_ms;
	if (!input->enabled || input->awake)
		return UINT32_MAX;
	if (input->charging != wrist->charging ||
	    (input->charging && wrist->state == OFF_WRIST_ACTIVE))
		return 1;
	if (input->charging)
		return wrist->state == OFF_WRIST_DEEP || wrist->usb_host ?
			       UINT32_MAX :
			       left(wrist->charge_t, charge_deep(deep_ms), now);
	if (wrist->no_sensor)
		return UINT32_MAX;
	if (off_wrist_is_held_by_workout(wrist))
		return left(wrist->workout_t, OFF_WRIST_WORKOUT_MS, now);
	uint32_t next = state_next_ms(wrist, now, idle_ms, deep_ms < idle_ms ? idle_ms : deep_ms);
	if (!wrist->steps_held || next == UINT32_MAX)
		return next;
	uint32_t wait = 1;
	if (steps_asked(wrist, now)) {
		wait = left(wrist->steps_asked_t, 2 * OFF_WRIST_STEPS_MS, now);
		if (next < wait) {
			uint32_t answer = left(wrist->steps_asked_t, OFF_WRIST_STEPS_MS, now);
			return next > answer ? next : answer;
		}
	}
	uint32_t ask = next > OFF_WRIST_STEPS_MS ? next - OFF_WRIST_STEPS_MS : 1;
	return ask > wait ? ask : wait;
}

static bool periodic(const struct off_wrist_probe *probe)
{
	return probe->state == OFF_WRIST_ACTIVE ?
		       probe->timed :
		       probe->sparse || probe->idle_ms < OFF_WRIST_EARLY_MS;
}

bool off_wrist_probe_is_due(const struct off_wrist_probe *probe, uint32_t now)
{
	if (!probe->allowed)
		return false;
	if (probe->state == OFF_WRIST_DEEP)
		return false;
	if (probe->state == OFF_WRIST_ACTIVE && probe->ambient)
		return probe->minute != probe->last_minute;
	uint32_t gone = now - probe->last_t;
	return (probe->next_state_ms <= OFF_WRIST_CONFIRM_MS && gone >= OFF_WRIST_RECENT_MS) ||
	       (periodic(probe) && gone >= OFF_WRIST_PROBE_MS);
}

uint32_t off_wrist_probe_get_next_ms(const struct off_wrist_probe *probe, uint32_t now)
{
	if (!probe->allowed || off_wrist_probe_is_due(probe, now))
		return probe->allowed ? 1 : UINT32_MAX;
	if (probe->state == OFF_WRIST_DEEP || (probe->state == OFF_WRIST_ACTIVE && probe->ambient))
		return UINT32_MAX;
	uint32_t next = UINT32_MAX;
	if (probe->next_state_ms != UINT32_MAX && probe->next_state_ms > OFF_WRIST_CONFIRM_MS)
		next = probe->next_state_ms - OFF_WRIST_CONFIRM_MS;
	if (periodic(probe)) {
		uint32_t period = ms_left(probe->last_t, OFF_WRIST_PROBE_MS, now);
		if (period < next)
			next = period;
	}
	return next;
}

bool off_wrist_is_wake_worn(const struct off_wrist *wrist, const char *cause, uint32_t now)
{
	static const char *const unworn[] = { "notification", "alarm", "pairing" };
	for (unsigned i = 0; i < sizeof unworn / sizeof *unworn; i++)
		if (!strcmp(cause, unworn[i]))
			return false;
	return strcmp(cause, "tilt") || !(wrist->charging || off_wrist_is_hw_off(wrist, now));
}

bool off_wrist_probe_is_expired(uint32_t started_t, uint32_t now)
{
	return now - started_t >= OFF_WRIST_PROBE_WAIT_MS;
}

uint32_t off_wrist_probe_get_wait_ms(uint32_t started_t, uint32_t now)
{
	uint32_t gone = now - started_t;
	if (gone < OFF_WRIST_PROBE_FIRST_MS)
		return OFF_WRIST_PROBE_FIRST_MS - gone;
	uint32_t next = OFF_WRIST_PROBE_RETRY_MS -
			(gone - OFF_WRIST_PROBE_FIRST_MS) % OFF_WRIST_PROBE_RETRY_MS;
	uint32_t end = ms_left(started_t, OFF_WRIST_PROBE_WAIT_MS, now);
	return next < end ? next : end;
}
