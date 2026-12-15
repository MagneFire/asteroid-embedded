#include "asteroid.h"
#include "power_policy.h"

#define AOD_MIN_LEVEL 10

uint8_t power_policy_aod_level(int awake_pct, unsigned pct)
{
	int max = AOD_BRIGHTNESS * 255 / 100;
	if (!pct)
		return (uint8_t)max;
	int level = awake_pct * 255 * (int)pct / 10000;
	if (level > max)
		level = max;
	return (uint8_t)(level < AOD_MIN_LEVEL ? AOD_MIN_LEVEL : level);
}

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

uint32_t nightstand_next_ms(const struct nightstand *n, uint32_t now, uint32_t delay_ms)
{
	return n->lost ? ms_left(n->lost_t, delay_ms, now) : UINT32_MAX;
}

void power_policy_charger(struct power_policy *p, uint32_t now)
{
	if (!p->awake)
		p->charger_wake = true;
	else if (now - p->last_activity > SLEEP_AFTER_MS - CHARGER_WAKE_MS)
		p->last_activity = now - (SLEEP_AFTER_MS - CHARGER_WAKE_MS);
}

enum power_step power_policy_step(struct power_policy *p, bool have_display, uint32_t now)
{
	/* The short charger wake only when nothing else wakes the watch. */
	if (p->charger_wake && !p->awake && !p->wake_request)
		p->wake_request = true;
	else
		p->charger_wake = false;
	if (p->keep_awake && p->awake && !p->sleep_request)
		p->last_activity = now;
	if (have_display && p->awake &&
	    (p->sleep_request || now - p->last_activity >= SLEEP_AFTER_MS))
		return POWER_STEP_SLEEP;
	if (have_display && !p->awake && p->wake_request)
		return POWER_STEP_WAKE;
	return POWER_STEP_NONE;
}

bool power_policy_aod(bool nightstand, bool nightstand_aod, bool aod, bool off_wrist)
{
	return nightstand ? nightstand_aod : aod && !off_wrist;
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

bool power_policy_peeking(struct power_policy *p, uint32_t now)
{
	if (p->peeking && (p->awake || peek_gone(p, now) >= (int32_t)PEEK_MS))
		p->peeking = false;
	return p->peeking;
}

uint32_t power_policy_peek_next_ms(const struct power_policy *p, uint32_t now)
{
	if (!p->peeking || p->awake)
		return UINT32_MAX;
	int32_t gone = peek_gone(p, now);
	return gone >= (int32_t)PEEK_MS ? 1 : (uint32_t)((int32_t)PEEK_MS - gone);
}

enum screen_state power_policy_screen(bool aod, bool peeking, bool peek_light)
{
	if (peeking)
		return peek_light ? SCREEN_LIT : SCREEN_AMBIENT;
	return aod ? SCREEN_AMBIENT : SCREEN_OFF;
}

/* Dark rooms need very little light; below the panel's lowest level
 * the pixels can dim it further. In bright light the hub's display
 * reads without any. */
static const struct {
	int32_t below_lux;
	uint8_t dbv, pixel;
} backlight_steps[] = {
	{ BACKLIGHT_DARK_LUX + 1, 10, 255 },
	{ 50, 20, 255 },
	{ 150, 60, 255 },
	{ 400, 140, 255 },
};

struct backlight power_policy_backlight(int32_t lux, int color)
{
	struct backlight b = { 0 };
	/* Without a reading the room is taken to be a dim one, where too
	 * much light glares and too little still shows the time. */
	if (lux < 0) {
		b.dbv = 10;
		b.pixel = 255;
	}
	for (unsigned i = 0; lux >= 0 && i < sizeof(backlight_steps) / sizeof(backlight_steps[0]);
	     i++) {
		if (lux < backlight_steps[i].below_lux) {
			b.dbv = backlight_steps[i].dbv;
			b.pixel = backlight_steps[i].pixel;
			break;
		}
	}
	b.red = color == BACKLIGHT_RED ||
		(color == BACKLIGHT_AUTO && lux >= 0 && lux <= BACKLIGHT_DARK_LUX);
	return b;
}

enum touch_use power_policy_touch(bool *wake_touch, bool awake, bool tap_wakes, bool down, bool up)
{
	if (!awake) {
		if (down && tap_wakes) {
			*wake_touch = true;
			return TOUCH_WAKE;
		}
		if (up)
			*wake_touch = false;
		return TOUCH_DROP;
	}
	if (*wake_touch) {
		*wake_touch = !up;
		return TOUCH_DROP;
	}
	return TOUCH_USE;
}

uint32_t power_policy_awake_next_ms(const struct power_policy *p, bool have_display, uint32_t now)
{
	if (!have_display || !p->awake || p->keep_awake)
		return UINT32_MAX;
	return ms_left(p->last_activity, SLEEP_AFTER_MS, now);
}

void power_policy_woke(struct power_policy *p, uint32_t now)
{
	p->last_activity = now;
	p->peeking = false;
	if (p->charger_wake)
		p->last_activity -= SLEEP_AFTER_MS - CHARGER_WAKE_MS;
	p->charger_wake = false;
}

enum key_action power_policy_key(struct key_state *k, bool key, bool irq, bool awake, uint32_t now)
{
	if (key != k->down) {
		k->down = key;
		if (key) {
			bool bounce = k->has_up && now - k->up_t < KEY_DEBOUNCE_MS;
			k->down_t = now;
			k->seen_t = now;
			k->swallow = bounce || !awake;
			return bounce || awake ? KEY_NONE : KEY_PRESS;
		}
		k->up_t = now;
		k->has_up = true;
		bool swallow = k->swallow;
		k->swallow = false;
		if (k->seen_t - k->down_t >= KEY_REBOOT_MS)
			return KEY_REBOOT;
		return swallow ? KEY_NONE : KEY_PRESS;
	}
	if (key) {
		k->seen_t = now;
		return KEY_NONE;
	}
	if (irq && (!k->has_up || now - k->up_t >= KEY_RELEASE_IRQ_MS)) {
		k->up_t = now;
		k->has_up = true;
		return KEY_PRESS;
	}
	return KEY_NONE;
}

uint32_t power_policy_key_next_ms(const struct key_state *k)
{
	return k->down ? KEY_POLL_MS : UINT32_MAX;
}
