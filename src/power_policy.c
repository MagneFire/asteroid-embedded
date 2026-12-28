#include "asteroid.h"
#include "power_policy.h"

bool nightstand_step(struct nightstand *n, bool usb, uint32_t now, uint32_t delay_ms)
{
	if (n->was_usb && !usb) {
		n->lost_t = now;
		n->lost = true;
	}
	n->was_usb = usb;
	if (n->lost && now - n->lost_t >= delay_ms)
		n->lost = false;
	return usb || n->lost;
}

uint32_t nightstand_get_next_ms(const struct nightstand *nightstand, uint32_t now,
				uint32_t delay_ms)
{
	return nightstand->lost ? ms_left(nightstand->lost_t, delay_ms, now) : UINT32_MAX;
}

void charger_aod_step(struct charger_aod *limit, const struct charger_aod_input *input,
		      uint32_t now, uint32_t limit_ms)
{
	bool plugged = input->cable && !limit->was_cable;
	limit->was_cable = input->cable;
	if (input->awake || plugged)
		limit->expired = false;
	if (input->awake || !input->cable || limit->expired || limit_ms == UINT32_MAX) {
		limit->running = false;
		return;
	}
	if (!limit->running) {
		limit->running = true;
		limit->start_t = now;
	}
	if (now - limit->start_t >= limit_ms) {
		limit->running = false;
		limit->expired = true;
	}
}

uint32_t charger_aod_get_next_ms(const struct charger_aod *limit, uint32_t now, uint32_t limit_ms)
{
	return limit->running ? ms_left(limit->start_t, limit_ms, now) : UINT32_MAX;
}

void power_policy_charger(struct power_policy *p, uint32_t now)
{
	if (!p->awake)
		p->charger_wake = true;
	else if (now - p->last_activity_t > SLEEP_AFTER_MS - CHARGER_WAKE_MS)
		p->last_activity_t = now - (SLEEP_AFTER_MS - CHARGER_WAKE_MS);
}

bool power_policy_cable(bool *plugged, const struct cable_input *input)
{
	if (!input->cable)
		*plugged = false;
	if (!input->irq || !input->cable || *plugged)
		return false;
	*plugged = true;
	return true;
}

bool power_policy_take_attached(bool *was_attached, bool attached)
{
	bool plugged = attached && !*was_attached;
	*was_attached = attached;
	return plugged;
}

enum power_step power_policy_step(struct power_policy *p, bool have_display, uint32_t now)
{
	/* The short charger wake only when nothing else wakes the watch. */
	if (p->charger_wake && !p->awake && !p->wake_request)
		p->wake_request = true;
	else
		p->charger_wake = false;
	if (p->keep_awake && p->awake && !p->sleep_request)
		p->last_activity_t = now;
	if (have_display && p->awake &&
	    (p->sleep_request || now - p->last_activity_t >= SLEEP_AFTER_MS))
		return POWER_STEP_SLEEP;
	if (have_display && !p->awake && p->wake_request)
		return POWER_STEP_WAKE;
	return POWER_STEP_NONE;
}

bool power_policy_aod(const struct aod_input *input)
{
	return input->nightstand ? input->nightstand_aod : input->aod && !input->suppressed;
}

void power_policy_peek(struct power_policy *p, uint32_t now, bool light)
{
	if (p->awake)
		return;
	p->peeking = true;
	p->peek_light = light;
	p->peek_t = now;
}

/* Signed: the peek may be stamped after the pass's own time. */
static int32_t peek_gone(const struct power_policy *p, uint32_t now)
{
	return (int32_t)(now - p->peek_t);
}

bool power_policy_is_peeking(struct power_policy *policy, uint32_t now)
{
	if (policy->peeking && (policy->awake || peek_gone(policy, now) >= (int32_t)PEEK_MS))
		policy->peeking = false;
	return policy->peeking;
}

uint32_t power_policy_peek_get_next_ms(const struct power_policy *policy, uint32_t now)
{
	if (!policy->peeking || policy->awake)
		return UINT32_MAX;
	int32_t gone = peek_gone(policy, now);
	return gone >= (int32_t)PEEK_MS ? 1 : (uint32_t)((int32_t)PEEK_MS - gone);
}

enum screen_state power_policy_screen(const struct screen_input *input)
{
	if (input->peeking)
		return input->peek_light ? SCREEN_LIT : SCREEN_AMBIENT;
	return input->aod ? SCREEN_AMBIENT : SCREEN_OFF;
}

enum device_screen power_policy_device_screen(bool awake, enum screen_state want)
{
	if (awake)
		return DEVICE_SCREEN_ON;
	return want == SCREEN_AMBIENT ? DEVICE_SCREEN_AMBIENT :
	       want == SCREEN_LIT     ? DEVICE_SCREEN_LIT :
					DEVICE_SCREEN_OFF;
}

enum touch_use power_policy_touch(bool *wake_touch, const struct touch_input *input)
{
	if (!input->awake) {
		if (input->down && input->tap_wakes) {
			*wake_touch = true;
			return TOUCH_WAKE;
		}
		if (input->up)
			*wake_touch = false;
		return TOUCH_DROP;
	}
	if (*wake_touch) {
		*wake_touch = !input->up;
		return TOUCH_DROP;
	}
	return TOUCH_USE;
}

uint32_t power_policy_awake_get_next_ms(const struct power_policy *policy, bool have_display,
					uint32_t now)
{
	if (!have_display || !policy->awake || policy->keep_awake)
		return UINT32_MAX;
	return ms_left(policy->last_activity_t, SLEEP_AFTER_MS, now);
}

void power_policy_woke(struct power_policy *p, uint32_t now)
{
	p->last_activity_t = now;
	p->peeking = false;
	if (p->charger_wake)
		p->last_activity_t -= SLEEP_AFTER_MS - CHARGER_WAKE_MS;
	p->charger_wake = false;
}

static void key_up(struct key_state *state, uint32_t edge_t, uint32_t now)
{
	state->up_t = now;
	state->up_edge_t = edge_t;
	state->has_up = true;
}

/* `edge_t` can be that of the release before this press. */
static bool key_bounced(const struct key_state *state, bool irq, uint32_t edge_t, uint32_t now)
{
	uint32_t press_t = irq && (int32_t)(edge_t - state->up_t) > 0 ? edge_t : now;
	return state->has_up && (int32_t)(press_t - state->up_edge_t) < KEY_DEBOUNCE_MS;
}

/* An interrupt with the key up before and after it. */
static bool key_tapped(const struct key_state *state, uint32_t edge_t)
{
	return !state->has_up || ((int32_t)(edge_t - state->up_t) >= KEY_RELEASE_IRQ_MS &&
				  (int32_t)(edge_t - state->up_edge_t) >= KEY_DEBOUNCE_MS);
}

enum key_action power_policy_key(struct key_state *state, const struct key_input *input,
				 uint32_t now)
{
	uint32_t edge_t = input->edge_t;
	/* The signed distances below only reach 2^31 ms. */
	if (state->has_up && now - state->up_t >= KEY_UP_OLD_MS)
		state->has_up = false;
	if (input->down != state->down) {
		state->down = input->down;
		if (input->down) {
			bool bounce = key_bounced(state, input->irq, edge_t, now);
			state->down_t = now;
			state->seen_t = now;
			state->swallow = bounce || !input->awake;
			return bounce || input->awake ? KEY_NONE : KEY_PRESS;
		}
		key_up(state, input->irq && (int32_t)(edge_t - state->seen_t) > 0 ? edge_t : now,
		       now);
		bool swallow = state->swallow;
		state->swallow = false;
		if (state->seen_t - state->down_t >= KEY_REBOOT_MS)
			return KEY_REBOOT;
		return swallow ? KEY_NONE : KEY_PRESS;
	}
	if (input->down) {
		state->seen_t = now;
		return KEY_NONE;
	}
	if (input->irq && key_tapped(state, edge_t)) {
		key_up(state, edge_t, now);
		return KEY_PRESS;
	}
	return KEY_NONE;
}

uint32_t power_policy_key_get_next_ms(const struct key_state *state)
{
	return state->down ? KEY_POLL_MS : UINT32_MAX;
}

bool power_policy_low_battery(bool *warned, uint32_t percent, bool charging)
{
	if (charging || percent >= LOW_BATTERY_END_PERCENT) {
		*warned = false;
		return false;
	}
	/* An empty reading is the gauge not being ready: a truly empty cell powers off. */
	if (*warned || !percent || percent > LOW_BATTERY_PERCENT)
		return false;
	*warned = true;
	return true;
}
