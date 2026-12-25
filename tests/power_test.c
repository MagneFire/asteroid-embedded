/* The sleep and wake decisions and nightstand timing, with fake time. */
#include <stdio.h>
#include "asteroid.h"
#include "power_policy.h"
#include "check.h"

static void nightstand(void)
{
	struct nightstand n = { 0 };
	CHECK(!nightstand_step(&n, false, 0, 5000));
	CHECK(nightstand_step(&n, true, 100, 5000));
	CHECK(nightstand_next_ms(&n, 100, 5000) == UINT32_MAX);
	/* Off the charger it counts for the delay. */
	CHECK(nightstand_step(&n, false, 1000, 5000));
	CHECK(nightstand_next_ms(&n, 2000, 5000) == 4000);
	CHECK(nightstand_step(&n, false, 5999, 5000));
	CHECK(!nightstand_step(&n, false, 6000, 5000));
	CHECK(nightstand_next_ms(&n, 6000, 5000) == UINT32_MAX);
	/* It stays expired when the clock wraps. */
	CHECK(!nightstand_step(&n, false, 1000 + 100, 5000));
	/* A zero delay ends it at once. */
	struct nightstand z = { 0 };
	nightstand_step(&z, true, 0, 0);
	CHECK(!nightstand_step(&z, false, 1, 0));
	/* Across the wrap of the clock. */
	struct nightstand w = { 0 };
	nightstand_step(&w, true, UINT32_MAX - 10, 100);
	CHECK(nightstand_step(&w, false, UINT32_MAX - 5, 100));
	CHECK(nightstand_step(&w, false, 50, 100));
	CHECK(!nightstand_step(&w, false, 95, 100));
}

static void device_screen(void)
{
	for (int want = SCREEN_OFF; want <= SCREEN_LIT; want++)
		CHECK(power_policy_device_screen(true, want) == DEVICE_SCREEN_ON);
	CHECK(power_policy_device_screen(false, SCREEN_OFF) == DEVICE_SCREEN_OFF);
	CHECK(power_policy_device_screen(false, SCREEN_AMBIENT) == DEVICE_SCREEN_AMBIENT);
	CHECK(power_policy_device_screen(false, SCREEN_LIT) == DEVICE_SCREEN_LIT);
}

static void timeout(void)
{
	struct power_policy p = { .awake = true };
	/* Waiting awake ends in time for the timeout. */
	CHECK(power_policy_awake_next_ms(&p, true, 0) == SLEEP_AFTER_MS);
	CHECK(power_policy_awake_next_ms(&p, true, SLEEP_AFTER_MS - 1) == 1);
	CHECK(power_policy_awake_next_ms(&p, true, SLEEP_AFTER_MS + 5) == 1);
	CHECK(power_policy_awake_next_ms(&p, false, 0) == UINT32_MAX);
	CHECK(power_policy_step(&p, true, SLEEP_AFTER_MS - 1) == POWER_STEP_NONE);
	CHECK(power_policy_step(&p, true, SLEEP_AFTER_MS) == POWER_STEP_SLEEP);
	CHECK(power_policy_step(&p, false, SLEEP_AFTER_MS) == POWER_STEP_NONE);
	/* Held awake it never times out, a request still works. */
	p.keep_awake = true;
	CHECK(power_policy_awake_next_ms(&p, true, 5 * SLEEP_AFTER_MS) == UINT32_MAX);
	CHECK(power_policy_step(&p, true, 5 * SLEEP_AFTER_MS) == POWER_STEP_NONE);
	CHECK(power_policy_step(&p, true, 7 * SLEEP_AFTER_MS) == POWER_STEP_NONE);
	p.sleep_request = true;
	CHECK(power_policy_step(&p, true, 7 * SLEEP_AFTER_MS + 1) == POWER_STEP_SLEEP);
}

static void peek(void)
{
	/* Awake a peek is ignored; asleep it lasts PEEK_MS and another one
	 * starts it over. */
	struct power_policy p = { .awake = true };
	power_policy_peek(&p, 100, false);
	CHECK(!power_policy_peeking(&p, 100));
	CHECK(power_policy_peek_next_ms(&p, 100) == UINT32_MAX);
	p.awake = false;
	CHECK(!power_policy_peeking(&p, 100));
	power_policy_peek(&p, 1000, false);
	CHECK(power_policy_peeking(&p, 1000));
	CHECK(power_policy_peek_next_ms(&p, 1000) == PEEK_MS);
	CHECK(power_policy_peeking(&p, 1000 + PEEK_MS - 1));
	CHECK(power_policy_peek_next_ms(&p, 1000 + PEEK_MS - 1) == 1);
	power_policy_peek(&p, 1000 + PEEK_MS - 1, false);
	CHECK(power_policy_peeking(&p, 1000 + PEEK_MS));
	CHECK(!power_policy_peeking(&p, 1000 + 2 * PEEK_MS - 1));
	CHECK(power_policy_peek_next_ms(&p, 1000 + 2 * PEEK_MS) == UINT32_MAX);
	/* Waking ends it, and it does not come back when the watch sleeps. */
	power_policy_peek(&p, 20000, false);
	p.awake = true;
	power_policy_woke(&p, 20100);
	CHECK(!p.peeking);
	p.awake = false;
	CHECK(!power_policy_peeking(&p, 20200));
	/* Stamped a little after the time the pass works with. */
	power_policy_peek(&p, 30000, false);
	CHECK(power_policy_peeking(&p, 29990));
	CHECK(power_policy_peek_next_ms(&p, 29990) == PEEK_MS + 10);
	/* Across the wrap of the clock. */
	power_policy_peek(&p, UINT32_MAX - 10, false);
	CHECK(power_policy_peeking(&p, PEEK_MS - 20));
	CHECK(power_policy_peek_next_ms(&p, PEEK_MS - 20) == 9);
	CHECK(!power_policy_peeking(&p, PEEK_MS - 11));
}

static void requests(void)
{
	/* Awake, both at once: sleep wins. Asleep, both at once: wake wins. */
	struct power_policy p = { .awake = true, .sleep_request = true, .wake_request = true };
	CHECK(power_policy_step(&p, true, 0) == POWER_STEP_SLEEP);
	p.awake = false;
	CHECK(power_policy_step(&p, true, 0) == POWER_STEP_WAKE);
	p.wake_request = false;
	CHECK(power_policy_step(&p, true, 0) == POWER_STEP_NONE);
}

static void charger(void)
{
	/* Asleep: a short wake. */
	struct power_policy p = { 0 };
	power_policy_charger(&p, 1000);
	CHECK(power_policy_step(&p, true, 1000) == POWER_STEP_WAKE);
	p.awake = true;
	power_policy_woke(&p, 1000);
	CHECK(!p.charger_wake);
	p.wake_request = false;
	CHECK(power_policy_step(&p, true, 1000 + CHARGER_WAKE_MS - 1) == POWER_STEP_NONE);
	CHECK(power_policy_step(&p, true, 1000 + CHARGER_WAKE_MS) == POWER_STEP_SLEEP);
	/* Asleep with another wake on its way: the full time. */
	struct power_policy q = { .wake_request = true };
	power_policy_charger(&q, 1000);
	CHECK(power_policy_step(&q, true, 1000) == POWER_STEP_WAKE);
	q.awake = true;
	power_policy_woke(&q, 1000);
	q.wake_request = false;
	CHECK(power_policy_step(&q, true, 1000 + SLEEP_AFTER_MS - 1) == POWER_STEP_NONE);
	/* Awake about to time out: at least the short wake. */
	struct power_policy r = { .awake = true };
	power_policy_charger(&r, SLEEP_AFTER_MS - 1);
	CHECK(power_policy_step(&r, true, SLEEP_AFTER_MS + CHARGER_WAKE_MS - 2) == POWER_STEP_NONE);
	CHECK(power_policy_step(&r, true, SLEEP_AFTER_MS + CHARGER_WAKE_MS - 1) ==
	      POWER_STEP_SLEEP);
}

static void cable(void)
{
	bool plugged = false;
	CHECK(!power_policy_cable(&plugged, false, false));
	CHECK(power_policy_cable(&plugged, true, true));
	CHECK(!power_policy_cable(&plugged, false, true));
	CHECK(!power_policy_cable(&plugged, true, true));
	CHECK(!power_policy_cable(&plugged, true, true));
	CHECK(!power_policy_cable(&plugged, true, false));
	CHECK(power_policy_cable(&plugged, true, true));
}

/* Off the wrist the normal face is off, the nightstand one is not. */
static void aod(void)
{
	for (int m = 0; m < 16; m++) {
		bool ns = m & 1, ns_aod = m & 2, normal = m & 4, off = m & 8;
		CHECK(power_policy_aod(ns, ns_aod, normal, off) == (ns ? ns_aod : normal && !off));
	}
}

/* Asleep on the charger, then off it, for each pair of settings: what
 * the screen does on the way, with a 5 s nightstand delay. */
static void unplug(void)
{
	for (int m = 0; m < 4; m++) {
		bool ns_aod = m & 1, normal = m & 2;
		enum screen_state ambient = ns_aod ? SCREEN_AMBIENT : SCREEN_OFF;
		struct nightstand n = { 0 };
		nightstand_step(&n, true, 0, 5000);
		CHECK(power_policy_screen(power_policy_aod(true, ns_aod, normal, false), false,
					  false) == ambient);
		bool attached = nightstand_step(&n, false, 1000, 5000);
		CHECK(power_policy_screen(power_policy_aod(attached, ns_aod, normal, false), false,
					  false) == ambient);
		CHECK(nightstand_next_ms(&n, 1000, 5000) == 5000);
		attached = nightstand_step(&n, false, 6000, 5000);
		CHECK(!attached);
		CHECK(power_policy_screen(power_policy_aod(attached, ns_aod, normal, false), false,
					  false) == (normal ? SCREEN_AMBIENT : SCREEN_OFF));
	}
}

/* A light peek shows the white screen over either state, and when it
 * ends the setting decides again. */
static void light(void)
{
	struct power_policy p = { 0 };
	for (int aod = 0; aod < 2; aod++) {
		enum screen_state rest = aod ? SCREEN_AMBIENT : SCREEN_OFF;
		CHECK(power_policy_screen(aod, power_policy_peeking(&p, 0), p.peek_light) == rest);
		power_policy_peek(&p, 1000, true);
		CHECK(power_policy_screen(aod, power_policy_peeking(&p, 1000), p.peek_light) ==
		      SCREEN_LIT);
		CHECK(power_policy_screen(aod, power_policy_peeking(&p, 1000 + PEEK_MS - 1),
					  p.peek_light) == SCREEN_LIT);
		CHECK(power_policy_screen(aod, power_policy_peeking(&p, 1000 + PEEK_MS),
					  p.peek_light) == rest);
	}
	/* The newest peek decides what shows, and starts the time over. */
	power_policy_peek(&p, 20000, true);
	power_policy_peek(&p, 21000, false);
	CHECK(power_policy_screen(false, power_policy_peeking(&p, 21000), p.peek_light) ==
	      SCREEN_AMBIENT);
	power_policy_peek(&p, 22000, true);
	CHECK(power_policy_screen(false, power_policy_peeking(&p, 22000 + PEEK_MS - 1),
				  p.peek_light) == SCREEN_LIT);
	/* Waking ends it. */
	p.awake = true;
	power_policy_woke(&p, 23000);
	p.awake = false;
	CHECK(power_policy_screen(false, power_policy_peeking(&p, 23001), p.peek_light) ==
	      SCREEN_OFF);
	/* Awake it is ignored. */
	p.awake = true;
	power_policy_peek(&p, 24000, true);
	CHECK(!power_policy_peeking(&p, 24000));
}

static void touches(void)
{
	bool held = false;
	/* A tap on the sleeping watch wakes it, none of it reaches the UI. */
	CHECK(power_policy_touch(&held, false, true, true, false) == TOUCH_WAKE && held);
	CHECK(power_policy_touch(&held, true, true, false, false) == TOUCH_DROP && held);
	CHECK(power_policy_touch(&held, true, true, false, true) == TOUCH_DROP && !held);
	CHECK(power_policy_touch(&held, true, true, true, false) == TOUCH_USE);
	/* Lifted before the wake finished. */
	CHECK(power_policy_touch(&held, false, true, true, false) == TOUCH_WAKE);
	CHECK(power_policy_touch(&held, false, true, false, true) == TOUCH_DROP && !held);
	/* With tap to wake off nothing happens. */
	CHECK(power_policy_touch(&held, false, false, true, false) == TOUCH_DROP && !held);
}

/* The interrupt comes as the key is read. */
static enum key_action key_at(struct key_state *state, bool key, bool irq, bool awake, uint32_t now)
{
	return power_policy_key(state, key, irq, now, awake, now);
}

static void keys(void)
{
	struct key_state k = { 0 };
	CHECK(power_policy_key_next_ms(&k) == UINT32_MAX);
	/* A press followed by a 60 s gap before release is not a long hold. */
	CHECK(key_at(&k, true, true, true, 1000) == KEY_NONE);
	CHECK(power_policy_key_next_ms(&k) == KEY_POLL_MS);
	CHECK(key_at(&k, false, false, true, 61000) == KEY_PRESS);
	CHECK(power_policy_key_next_ms(&k) == UINT32_MAX);
	/* A release interrupt just after the release does not double-fire. */
	CHECK(key_at(&k, false, true, false, 61050) == KEY_NONE);
	/* An interrupt-only tap (too brief to sample down) still presses. */
	CHECK(key_at(&k, false, true, false, 61000 + KEY_RELEASE_IRQ_MS) == KEY_PRESS);
	/* A genuine 3 s hold seen down past KEY_REBOOT_MS reboots on release. */
	CHECK(key_at(&k, true, true, true, 70000) == KEY_NONE);
	CHECK(key_at(&k, true, false, true, 70000 + KEY_REBOOT_MS - 1) == KEY_NONE);
	CHECK(key_at(&k, true, false, true, 70000 + KEY_REBOOT_MS) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 70000 + KEY_REBOOT_MS + 50) == KEY_REBOOT);
	CHECK(power_policy_key_next_ms(&k) == UINT32_MAX);
	/* Held almost 3 s, then released after a long gap: still a short press. */
	CHECK(key_at(&k, true, true, true, 80000) == KEY_NONE);
	CHECK(key_at(&k, true, false, true, 80000 + KEY_REBOOT_MS - 1) == KEY_NONE);
	CHECK(key_at(&k, false, false, true, 140000) == KEY_PRESS);
	/* Asleep, the 3 s hold wakes on press and still reboots on release. */
	CHECK(key_at(&k, true, true, false, 150000) == KEY_PRESS);
	CHECK(key_at(&k, true, false, true, 150000 + KEY_REBOOT_MS) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 150000 + KEY_REBOOT_MS + 50) == KEY_REBOOT);
}

static void key_bounce(void)
{
	struct key_state k = { 0 };
	/* Asleep, a press wakes at once and its release is swallowed. */
	CHECK(key_at(&k, true, true, false, 1000) == KEY_PRESS);
	CHECK(key_at(&k, false, true, true, 1100) == KEY_NONE);
	/* An intentional press past KEY_DEBOUNCE_MS sleeps on release. */
	CHECK(key_at(&k, true, true, true, 1100 + KEY_DEBOUNCE_MS) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 1400) == KEY_PRESS);
	/* Its release bouncing, now asleep, does not wake back up. */
	CHECK(key_at(&k, true, true, false, 1420) == KEY_NONE);
	CHECK(key_at(&k, false, true, false, 1430) == KEY_NONE);
	CHECK(key_at(&k, false, true, false, 1430 + KEY_RELEASE_IRQ_MS - 1) == KEY_NONE);

	/* Press bounce asleep: the edge's first sample reads high and wakes,
	 * the contact then settles low and its release is swallowed. */
	CHECK(key_at(&k, false, true, false, 5000) == KEY_PRESS);
	CHECK(key_at(&k, true, true, true, 5010) == KEY_NONE);
	CHECK(key_at(&k, true, false, true, 5010 + KEY_POLL_MS) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 5200) == KEY_NONE);

	/* Several bounces during a waking press: one wake, nothing more. */
	CHECK(key_at(&k, true, true, false, 10000) == KEY_PRESS);
	CHECK(key_at(&k, false, true, true, 10005) == KEY_NONE);
	CHECK(key_at(&k, true, true, true, 10010) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 10015) == KEY_NONE);
	CHECK(key_at(&k, true, true, true, 10020) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 10300) == KEY_NONE);
	/* Release bounce after waking does not put it back to sleep. */
	CHECK(key_at(&k, true, true, true, 10340) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 10360) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 10360 + KEY_RELEASE_IRQ_MS - 1) == KEY_NONE);

	/* Press bounce awake: sleeps on the edge, then the settled contact is
	 * held past KEY_DEBOUNCE_MS and its release does not wake it again. */
	CHECK(key_at(&k, false, true, true, 20000) == KEY_PRESS);
	CHECK(key_at(&k, true, true, false, 20010) == KEY_NONE);
	CHECK(key_at(&k, true, false, false, 20010 + KEY_DEBOUNCE_MS * 2) == KEY_NONE);
	CHECK(key_at(&k, false, true, false, 20500) == KEY_NONE);
	/* An intentional press after that wakes normally. */
	CHECK(key_at(&k, true, true, false, 20500 + KEY_DEBOUNCE_MS) == KEY_PRESS);
	CHECK(key_at(&k, false, true, true, 20800) == KEY_NONE);

	/* A 3 s hold that started with a press bounce still reboots. */
	CHECK(key_at(&k, false, true, false, 30000) == KEY_PRESS);
	CHECK(key_at(&k, true, true, true, 30010) == KEY_NONE);
	CHECK(key_at(&k, true, false, true, 30010 + KEY_REBOOT_MS) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 30010 + KEY_REBOOT_MS + 50) == KEY_REBOOT);

	/* A brief tap right after boot is not taken for a bounce. */
	struct key_state boot = { 0 };
	CHECK(key_at(&boot, false, true, false, KEY_DEBOUNCE_MS - 100) == KEY_PRESS);
	struct key_state boot_held = { 0 };
	CHECK(key_at(&boot_held, true, true, false, 10) == KEY_PRESS);
}

static void key_edges(void)
{
	struct key_state state = { 0 };
	CHECK(key_at(&state, true, true, true, 1000) == KEY_NONE);
	CHECK(key_at(&state, false, false, true, 1100) == KEY_PRESS);
	/* The release's own interrupt, only seen 300 ms later. */
	CHECK(power_policy_key(&state, false, true, 1105, false, 1400) == KEY_NONE);
	CHECK(power_policy_key(&state, false, true, 1095, false, 1500) == KEY_NONE);
	/* A new press 250 ms after it, seen at once or later. */
	CHECK(power_policy_key(&state, false, true, 1350, false, 1350) == KEY_PRESS);
	CHECK(power_policy_key(&state, false, true, 1600, true, 1900) == KEY_PRESS);

	/* Across the clock's wrap. */
	struct key_state wrap = { 0 };
	CHECK(key_at(&wrap, true, true, true, UINT32_MAX - 200) == KEY_NONE);
	CHECK(key_at(&wrap, false, false, true, UINT32_MAX - 100) == KEY_PRESS);
	CHECK(power_policy_key(&wrap, false, true, UINT32_MAX - 90, false, 200) == KEY_NONE);
	CHECK(power_policy_key(&wrap, false, true, 150, false, 200) == KEY_PRESS);

	/* A tap after 30 days without one. */
	struct key_state unused = { 0 };
	CHECK(key_at(&unused, true, true, true, 1000) == KEY_NONE);
	CHECK(key_at(&unused, false, true, true, 1100) == KEY_PRESS);
	CHECK(key_at(&unused, false, true, false, 1100 + 0x90000000u) == KEY_PRESS);
}

static void low_battery(void)
{
	bool warned = false;
	CHECK(!power_policy_low_battery(&warned, 50, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PCT + 1, false));
	CHECK(power_policy_low_battery(&warned, LOW_BATTERY_PCT, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PCT - 1, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PCT, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PCT + 1, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PCT, false));
	CHECK(!power_policy_low_battery(&warned, 10, true));
	CHECK(power_policy_low_battery(&warned, 10, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_END, false));
	CHECK(power_policy_low_battery(&warned, LOW_BATTERY_PCT, false));
	bool fresh = false;
	CHECK(!power_policy_low_battery(&fresh, 5, true));
	CHECK(!fresh);
	CHECK(!power_policy_low_battery(&fresh, 0, false));
	CHECK(!fresh);
}

int main(void)
{
	device_screen();
	aod();
	unplug();
	touches();
	keys();
	key_bounce();
	key_edges();
	nightstand();
	peek();
	light();
	timeout();
	requests();
	charger();
	low_battery();
	cable();
	if (failures)
		return 1;
	puts("power_test: ok");
	return 0;
}
