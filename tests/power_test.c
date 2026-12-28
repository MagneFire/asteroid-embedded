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
	CHECK(nightstand_get_next_ms(&n, 100, 5000) == UINT32_MAX);
	/* Off the charger it counts for the delay. */
	CHECK(nightstand_step(&n, false, 1000, 5000));
	CHECK(nightstand_get_next_ms(&n, 2000, 5000) == 4000);
	CHECK(nightstand_step(&n, false, 5999, 5000));
	CHECK(!nightstand_step(&n, false, 6000, 5000));
	CHECK(nightstand_get_next_ms(&n, 6000, 5000) == UINT32_MAX);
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
	CHECK(power_policy_awake_get_next_ms(&p, true, 0) == SLEEP_AFTER_MS);
	CHECK(power_policy_awake_get_next_ms(&p, true, SLEEP_AFTER_MS - 1) == 1);
	CHECK(power_policy_awake_get_next_ms(&p, true, SLEEP_AFTER_MS + 5) == 1);
	CHECK(power_policy_awake_get_next_ms(&p, false, 0) == UINT32_MAX);
	CHECK(power_policy_step(&p, true, SLEEP_AFTER_MS - 1) == POWER_STEP_NONE);
	CHECK(power_policy_step(&p, true, SLEEP_AFTER_MS) == POWER_STEP_SLEEP);
	CHECK(power_policy_step(&p, false, SLEEP_AFTER_MS) == POWER_STEP_NONE);
	/* Held awake it never times out, a request still works. */
	p.keep_awake = true;
	CHECK(power_policy_awake_get_next_ms(&p, true, 5 * SLEEP_AFTER_MS) == UINT32_MAX);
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
	CHECK(!power_policy_is_peeking(&p, 100));
	CHECK(power_policy_peek_get_next_ms(&p, 100) == UINT32_MAX);
	p.awake = false;
	CHECK(!power_policy_is_peeking(&p, 100));
	power_policy_peek(&p, 1000, false);
	CHECK(power_policy_is_peeking(&p, 1000));
	CHECK(power_policy_peek_get_next_ms(&p, 1000) == PEEK_MS);
	CHECK(power_policy_is_peeking(&p, 1000 + PEEK_MS - 1));
	CHECK(power_policy_peek_get_next_ms(&p, 1000 + PEEK_MS - 1) == 1);
	power_policy_peek(&p, 1000 + PEEK_MS - 1, false);
	CHECK(power_policy_is_peeking(&p, 1000 + PEEK_MS));
	CHECK(!power_policy_is_peeking(&p, 1000 + 2 * PEEK_MS - 1));
	CHECK(power_policy_peek_get_next_ms(&p, 1000 + 2 * PEEK_MS) == UINT32_MAX);
	/* Waking ends it, and it does not come back when the watch sleeps. */
	power_policy_peek(&p, 20000, false);
	p.awake = true;
	power_policy_woke(&p, 20100);
	CHECK(!p.peeking);
	p.awake = false;
	CHECK(!power_policy_is_peeking(&p, 20200));
	/* Stamped a little after the time the pass works with. */
	power_policy_peek(&p, 30000, false);
	CHECK(power_policy_is_peeking(&p, 29990));
	CHECK(power_policy_peek_get_next_ms(&p, 29990) == PEEK_MS + 10);
	/* Across the wrap of the clock. */
	power_policy_peek(&p, UINT32_MAX - 10, false);
	CHECK(power_policy_is_peeking(&p, PEEK_MS - 20));
	CHECK(power_policy_peek_get_next_ms(&p, PEEK_MS - 20) == 9);
	CHECK(!power_policy_is_peeking(&p, PEEK_MS - 11));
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
	CHECK(!power_policy_cable(&plugged, &(const struct cable_input){ 0 }));
	CHECK(power_policy_cable(&plugged,
				 &(const struct cable_input){ .irq = true, .cable = true }));
	CHECK(!power_policy_cable(&plugged, &(const struct cable_input){ .cable = true }));
	CHECK(!power_policy_cable(&plugged,
				  &(const struct cable_input){ .irq = true, .cable = true }));
	CHECK(!power_policy_cable(&plugged,
				  &(const struct cable_input){ .irq = true, .cable = true }));
	CHECK(!power_policy_cable(&plugged, &(const struct cable_input){ .irq = true }));
	CHECK(power_policy_cable(&plugged,
				 &(const struct cable_input){ .irq = true, .cable = true }));
}

static void attached(void)
{
	bool was_attached = false;
	CHECK(!power_policy_take_attached(&was_attached, false));
	CHECK(power_policy_take_attached(&was_attached, true));
	/* Cinema mode turned on while charging is kept. */
	CHECK(!power_policy_take_attached(&was_attached, true));
	CHECK(!power_policy_take_attached(&was_attached, false));
	CHECK(power_policy_take_attached(&was_attached, true));
}

/* Off the wrist or in cinema mode the normal face is off, the
 * nightstand one is not. */
static void aod(void)
{
	for (int m = 0; m < 16; m++) {
		bool ns = m & 1, ns_aod = m & 2, normal = m & 4, suppressed = m & 8;
		struct aod_input input = { .nightstand = ns,
					   .nightstand_aod = ns_aod,
					   .aod = normal,
					   .suppressed = suppressed };
		CHECK(power_policy_aod(&input) == (ns ? ns_aod : normal && !suppressed));
	}
}

static enum screen_state asleep_screen(const struct aod_input *input)
{
	struct screen_input screen = { .aod = power_policy_aod(input) };
	return power_policy_screen(&screen);
}

static enum screen_state peek_screen(struct power_policy *policy, bool aod, uint32_t now)
{
	struct screen_input screen = { .aod = aod,
				       .peeking = power_policy_is_peeking(policy, now),
				       .peek_light = policy->peek_light };
	return power_policy_screen(&screen);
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
		CHECK(asleep_screen(&(const struct aod_input){ .nightstand = true,
							       .nightstand_aod = ns_aod,
							       .aod = normal }) == ambient);
		bool attached = nightstand_step(&n, false, 1000, 5000);
		CHECK(asleep_screen(&(const struct aod_input){ .nightstand = attached,
							       .nightstand_aod = ns_aod,
							       .aod = normal }) == ambient);
		CHECK(nightstand_get_next_ms(&n, 1000, 5000) == 5000);
		attached = nightstand_step(&n, false, 6000, 5000);
		CHECK(!attached);
		CHECK(asleep_screen(&(const struct aod_input){
			      .nightstand = attached, .nightstand_aod = ns_aod, .aod = normal }) ==
		      (normal ? SCREEN_AMBIENT : SCREEN_OFF));
	}
}

static enum screen_state charger_screen(const struct charger_aod *limit, bool attached, bool normal)
{
	return asleep_screen(&(const struct aod_input){
		.nightstand = attached, .nightstand_aod = !limit->expired, .aod = normal });
}

static const struct charger_aod_input off_cable, on_cable = { .cable = true },
						 awake_on_cable = { .awake = true, .cable = true };

/* The face goes off after the limit, and only waking or a new plug-in
 * brings it back. */
static void charger_limit(void)
{
	struct charger_aod limit = { 0 };
	charger_aod_step(&limit, &awake_on_cable, 0, CHARGER_AOD_MS);
	CHECK(charger_aod_get_next_ms(&limit, 0, CHARGER_AOD_MS) == UINT32_MAX);
	/* The time awake on the cable does not count. */
	charger_aod_step(&limit, &on_cable, 60000, CHARGER_AOD_MS);
	CHECK(charger_aod_get_next_ms(&limit, 60000, CHARGER_AOD_MS) == CHARGER_AOD_MS);
	charger_aod_step(&limit, &on_cable, 60000 + CHARGER_AOD_MS - 1, CHARGER_AOD_MS);
	CHECK(charger_screen(&limit, true, false) == SCREEN_AMBIENT);
	CHECK(charger_aod_get_next_ms(&limit, 60000 + CHARGER_AOD_MS - 1, CHARGER_AOD_MS) == 1);
	charger_aod_step(&limit, &on_cable, 60000 + CHARGER_AOD_MS, CHARGER_AOD_MS);
	CHECK(charger_screen(&limit, true, false) == SCREEN_OFF);
	CHECK(charger_aod_get_next_ms(&limit, 60000 + CHARGER_AOD_MS, CHARGER_AOD_MS) ==
	      UINT32_MAX);
	/* It stays expired when the clock wraps. */
	charger_aod_step(&limit, &on_cable, 60000, CHARGER_AOD_MS);
	charger_aod_step(&limit, &on_cable, 60001, CHARGER_AOD_MS);
	CHECK(limit.expired);
	/* Waking starts it over. */
	charger_aod_step(&limit, &awake_on_cable, 70000, CHARGER_AOD_MS);
	CHECK(!limit.expired);
	charger_aod_step(&limit, &on_cable, 80000, CHARGER_AOD_MS);
	CHECK(charger_aod_get_next_ms(&limit, 80000, CHARGER_AOD_MS) == CHARGER_AOD_MS);
	/* So does a wake in the middle of it. */
	charger_aod_step(&limit, &awake_on_cable, 90000, CHARGER_AOD_MS);
	CHECK(charger_aod_get_next_ms(&limit, 90000, CHARGER_AOD_MS) == UINT32_MAX);
	charger_aod_step(&limit, &on_cable, 100000, CHARGER_AOD_MS);
	CHECK(charger_aod_get_next_ms(&limit, 100000, CHARGER_AOD_MS) == CHARGER_AOD_MS);
}

/* A cable that appears while asleep starts the limit. */
static void charger_limit_plugged(void)
{
	struct charger_aod limit = { 0 };
	charger_aod_step(&limit, &off_cable, 0, 1000);
	charger_aod_step(&limit, &off_cable, 5000, 1000);
	CHECK(!limit.expired && charger_aod_get_next_ms(&limit, 5000, 1000) == UINT32_MAX);
	charger_aod_step(&limit, &on_cable, 6000, 1000);
	CHECK(charger_aod_get_next_ms(&limit, 6000, 1000) == 1000);
	/* Removed before the end it stops, and the next one gets all of it. */
	charger_aod_step(&limit, &off_cable, 6500, 1000);
	CHECK(charger_aod_get_next_ms(&limit, 6500, 1000) == UINT32_MAX);
	charger_aod_step(&limit, &off_cable, 9000, 1000);
	CHECK(!limit.expired);
	charger_aod_step(&limit, &on_cable, 10000, 1000);
	CHECK(charger_aod_get_next_ms(&limit, 10000, 1000) == 1000);
	charger_aod_step(&limit, &on_cable, 11000, 1000);
	CHECK(limit.expired);
	charger_aod_step(&limit, &off_cable, 12000, 1000);
	CHECK(limit.expired);
	charger_aod_step(&limit, &on_cable, 13000, 1000);
	CHECK(!limit.expired && charger_aod_get_next_ms(&limit, 13000, 1000) == 1000);
	/* Across the wrap of the clock. */
	struct charger_aod wrapped = { 0 };
	charger_aod_step(&wrapped, &on_cable, UINT32_MAX - 99, 1000);
	charger_aod_step(&wrapped, &on_cable, 899, 1000);
	CHECK(!wrapped.expired && charger_aod_get_next_ms(&wrapped, 899, 1000) == 1);
	charger_aod_step(&wrapped, &on_cable, 900, 1000);
	CHECK(wrapped.expired);
}

/* As for an LCD panel. */
static void charger_no_limit(void)
{
	struct charger_aod limit = { 0 };
	for (uint32_t hour = 0; hour < 72; hour++) {
		uint32_t now = hour * 3600 * 1000;
		charger_aod_step(&limit, &on_cable, now, UINT32_MAX);
		CHECK(charger_screen(&limit, true, false) == SCREEN_AMBIENT);
		CHECK(charger_aod_get_next_ms(&limit, now, UINT32_MAX) == UINT32_MAX);
	}
}

/* Off the charger with the face expired, it does not show for the
 * nightstand delay. After that the normal setting applies. */
static void charger_limit_unplug(void)
{
	for (int normal = 0; normal < 2; normal++) {
		struct nightstand stand = { 0 };
		struct charger_aod limit = { 0 };
		nightstand_step(&stand, true, 0, 5000);
		charger_aod_step(&limit, &on_cable, 0, 1000);
		charger_aod_step(&limit, &on_cable, 1000, 1000);
		for (uint32_t now = 2000; now < 7000; now += 500) {
			bool attached = nightstand_step(&stand, false, now, 5000);
			charger_aod_step(&limit, &off_cable, now, 1000);
			CHECK(attached);
			CHECK(charger_screen(&limit, attached, normal) == SCREEN_OFF);
		}
		bool attached = nightstand_step(&stand, false, 7000, 5000);
		charger_aod_step(&limit, &off_cable, 7000, 1000);
		CHECK(charger_screen(&limit, attached, normal) ==
		      (normal ? SCREEN_AMBIENT : SCREEN_OFF));
	}
}

/* A light peek shows the white screen over either state, and when it
 * ends the setting decides again. */
static void light(void)
{
	struct power_policy p = { 0 };
	for (int aod = 0; aod < 2; aod++) {
		enum screen_state rest = aod ? SCREEN_AMBIENT : SCREEN_OFF;
		CHECK(peek_screen(&p, aod, 0) == rest);
		power_policy_peek(&p, 1000, true);
		CHECK(peek_screen(&p, aod, 1000) == SCREEN_LIT);
		CHECK(peek_screen(&p, aod, 1000 + PEEK_MS - 1) == SCREEN_LIT);
		CHECK(peek_screen(&p, aod, 1000 + PEEK_MS) == rest);
	}
	/* The newest peek decides what shows, and starts the time over. */
	power_policy_peek(&p, 20000, true);
	power_policy_peek(&p, 21000, false);
	CHECK(peek_screen(&p, false, 21000) == SCREEN_AMBIENT);
	power_policy_peek(&p, 22000, true);
	CHECK(peek_screen(&p, false, 22000 + PEEK_MS - 1) == SCREEN_LIT);
	/* Waking ends it. */
	p.awake = true;
	power_policy_woke(&p, 23000);
	p.awake = false;
	CHECK(peek_screen(&p, false, 23001) == SCREEN_OFF);
	/* Awake it is ignored. */
	p.awake = true;
	power_policy_peek(&p, 24000, true);
	CHECK(!power_policy_is_peeking(&p, 24000));
}

static void touches(void)
{
	bool held = false;
	/* A tap on the sleeping watch wakes it, none of it reaches the UI. */
	CHECK(power_policy_touch(&held,
				 &(const struct touch_input){ .tap_wakes = true, .down = true }) ==
		      TOUCH_WAKE &&
	      held);
	CHECK(power_policy_touch(&held,
				 &(const struct touch_input){ .awake = true, .tap_wakes = true }) ==
		      TOUCH_DROP &&
	      held);
	CHECK(power_policy_touch(&held, &(const struct touch_input){ .awake = true,
								     .tap_wakes = true,
								     .up = true }) == TOUCH_DROP &&
	      !held);
	CHECK(power_policy_touch(&held, &(const struct touch_input){ .awake = true,
								     .tap_wakes = true,
								     .down = true }) == TOUCH_USE);
	/* Lifted before the wake finished. */
	CHECK(power_policy_touch(&held, &(const struct touch_input){ .tap_wakes = true,
								     .down = true }) == TOUCH_WAKE);
	CHECK(power_policy_touch(&held, &(const struct touch_input){ .tap_wakes = true,
								     .up = true }) == TOUCH_DROP &&
	      !held);
	/* With tap to wake off nothing happens. */
	CHECK(power_policy_touch(&held, &(const struct touch_input){ .down = true }) ==
		      TOUCH_DROP &&
	      !held);
}

/* The interrupt comes as the key is read. */
static enum key_action key_at(struct key_state *state, bool key, bool irq, bool awake, uint32_t now)
{
	return power_policy_key(state,
				&(const struct key_input){
					.down = key, .irq = irq, .awake = awake, .edge_ms = now },
				now);
}

static void keys(void)
{
	struct key_state k = { 0 };
	CHECK(power_policy_key_get_next_ms(&k) == UINT32_MAX);
	/* A press followed by a 60 s gap before release is not a long hold. */
	CHECK(key_at(&k, true, true, true, 1000) == KEY_NONE);
	CHECK(power_policy_key_get_next_ms(&k) == KEY_POLL_MS);
	CHECK(key_at(&k, false, false, true, 61000) == KEY_PRESS);
	CHECK(power_policy_key_get_next_ms(&k) == UINT32_MAX);
	/* A release interrupt just after the release does not double-fire. */
	CHECK(key_at(&k, false, true, false, 61000 + KEY_DEBOUNCE_MS - 1) == KEY_NONE);
	/* An interrupt-only tap (too brief to sample down) still presses. */
	CHECK(key_at(&k, false, true, false, 61000 + KEY_DEBOUNCE_MS) == KEY_PRESS);
	/* A genuine 3 s hold seen down past KEY_REBOOT_MS reboots on release. */
	CHECK(key_at(&k, true, true, true, 70000) == KEY_NONE);
	CHECK(key_at(&k, true, false, true, 70000 + KEY_REBOOT_MS - 1) == KEY_NONE);
	CHECK(key_at(&k, true, false, true, 70000 + KEY_REBOOT_MS) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 70000 + KEY_REBOOT_MS + 50) == KEY_REBOOT);
	CHECK(power_policy_key_get_next_ms(&k) == UINT32_MAX);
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
	CHECK(key_at(&k, false, true, false, 1430 + KEY_DEBOUNCE_MS - 1) == KEY_NONE);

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
	CHECK(key_at(&k, true, true, true, 10320) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 10340) == KEY_NONE);
	CHECK(key_at(&k, false, true, true, 10340 + KEY_DEBOUNCE_MS - 1) == KEY_NONE);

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
	CHECK(key_at(&boot, false, true, false, KEY_DEBOUNCE_MS - 30) == KEY_PRESS);
	struct key_state boot_held = { 0 };
	CHECK(key_at(&boot_held, true, true, false, 10) == KEY_PRESS);
}

static void key_edges(void)
{
	struct key_state state = { 0 };
	CHECK(key_at(&state, true, true, true, 1000) == KEY_NONE);
	CHECK(key_at(&state, false, false, true, 1100) == KEY_PRESS);
	/* The release's own interrupt, only seen 300 ms later. */
	CHECK(power_policy_key(&state, &(const struct key_input){ .irq = true, .edge_ms = 1105 },
			       1400) == KEY_NONE);
	CHECK(power_policy_key(&state, &(const struct key_input){ .irq = true, .edge_ms = 1095 },
			       1500) == KEY_NONE);
	/* A new press 250 ms after it, seen at once or later. */
	CHECK(power_policy_key(&state, &(const struct key_input){ .irq = true, .edge_ms = 1350 },
			       1350) == KEY_PRESS);
	CHECK(power_policy_key(
		      &state,
		      &(const struct key_input){ .irq = true, .awake = true, .edge_ms = 1600 },
		      1900) == KEY_PRESS);

	/* Across the clock's wrap. */
	struct key_state wrap = { 0 };
	CHECK(key_at(&wrap, true, true, true, UINT32_MAX - 200) == KEY_NONE);
	CHECK(key_at(&wrap, false, false, true, UINT32_MAX - 100) == KEY_PRESS);
	CHECK(power_policy_key(&wrap,
			       &(const struct key_input){ .irq = true, .edge_ms = UINT32_MAX - 90 },
			       200) == KEY_NONE);
	CHECK(power_policy_key(&wrap, &(const struct key_input){ .irq = true, .edge_ms = 150 },
			       200) == KEY_PRESS);

	/* A tap after 30 days without one. */
	struct key_state unused = { 0 };
	CHECK(key_at(&unused, true, true, true, 1000) == KEY_NONE);
	CHECK(key_at(&unused, false, true, true, 1100) == KEY_PRESS);
	struct key_state unused_press = unused;
	CHECK(key_at(&unused, false, true, false, 1100 + 0x90000000u) == KEY_PRESS);
	/* The same for a press, with and without its interrupt. */
	struct key_state unused_poll = unused_press;
	CHECK(key_at(&unused_press, true, true, false, 1100 + 0x90000000u) == KEY_PRESS);
	CHECK(key_at(&unused_poll, true, false, false, 1100 + 0x90000000u) == KEY_PRESS);
}

/* The screen goes off on a release, in a pass of about 136 ms. */
static struct key_state key_slept(uint32_t up_t)
{
	struct key_state state = { 0 };
	CHECK(key_at(&state, true, true, true, up_t - 100) == KEY_NONE);
	CHECK(key_at(&state, false, true, true, up_t) == KEY_PRESS);
	return state;
}

static void key_slow_pass(void)
{
	const uint32_t up_times[] = { 1000, UINT32_MAX - 80 };
	for (unsigned i = 0; i < ARRAY_SIZE(up_times); i++) {
		uint32_t up_t = up_times[i];

		/* Pressed and released before the pass ends. */
		struct key_state tap = key_slept(up_t);
		CHECK(power_policy_key(
			      &tap, &(const struct key_input){ .irq = true, .edge_ms = up_t + 60 },
			      up_t + 136) == KEY_PRESS);

		/* Still held when it ends. */
		struct key_state held = key_slept(up_t);
		CHECK(power_policy_key(&held,
				       &(const struct key_input){
					       .down = true, .irq = true, .edge_ms = up_t + 60 },
				       up_t + 136) == KEY_PRESS);
		CHECK(key_at(&held, false, true, true, up_t + 200) == KEY_NONE);

		/* The first contact of a bouncing press turned the screen off. */
		struct key_state bounce = { 0 };
		CHECK(key_at(&bounce, false, true, true, up_t) == KEY_PRESS);
		CHECK(power_policy_key(&bounce,
				       &(const struct key_input){
					       .down = true, .irq = true, .edge_ms = up_t + 10 },
				       up_t + 136) == KEY_NONE);
		CHECK(key_at(&bounce, true, false, false, up_t + 186) == KEY_NONE);
		CHECK(key_at(&bounce, false, true, false, up_t + 300) == KEY_NONE);
	}
}

/* The release is read some time after it happened. */
static void key_late_release(void)
{
	const uint32_t up_times[] = { 1000, UINT32_MAX - 200 };
	for (unsigned i = 0; i < ARRAY_SIZE(up_times); i++) {
		uint32_t up_t = up_times[i];

		/* A tap in the pass that turns the screen off wakes, and a
		 * press 50 ms after it, in the wake's pass, is a new one. */
		struct key_state tap = key_slept(up_t);
		CHECK(power_policy_key(
			      &tap, &(const struct key_input){ .irq = true, .edge_ms = up_t + 120 },
			      up_t + 136) == KEY_PRESS);
		struct key_state short_tap = tap;
		CHECK(power_policy_key(&tap,
				       &(const struct key_input){ .down = true,
								  .irq = true,
								  .awake = true,
								  .edge_ms = up_t + 170 },
				       up_t + 214) == KEY_NONE);
		CHECK(key_at(&tap, false, true, true, up_t + 260) == KEY_PRESS);
		/* Over within that pass too, with the time of its press. */
		CHECK(power_policy_key(&short_tap,
				       &(const struct key_input){
					       .irq = true, .awake = true, .edge_ms = up_t + 170 },
				       up_t + 214) == KEY_PRESS);
		/* A press asleep after a tap does not wait for its release. */
		struct key_state asleep = key_slept(up_t);
		CHECK(power_policy_key(&asleep,
				       &(const struct key_input){ .irq = true,
								  .edge_ms = up_t + 120 },
				       up_t + 136) == KEY_PRESS);
		CHECK(power_policy_key(&asleep,
				       &(const struct key_input){
					       .down = true, .irq = true, .edge_ms = up_t + 170 },
				       up_t + 171) == KEY_PRESS);

		/* Let go during the pass that wakes, pressed again 60 ms later. */
		struct key_state woke = { 0 };
		CHECK(key_at(&woke, true, true, false, up_t) == KEY_PRESS);
		CHECK(power_policy_key(&woke,
				       &(const struct key_input){
					       .irq = true, .awake = true, .edge_ms = up_t + 80 },
				       up_t + 134) == KEY_NONE);
		CHECK(power_policy_key(&woke,
				       &(const struct key_input){ .down = true,
								  .irq = true,
								  .awake = true,
								  .edge_ms = up_t + 140 },
				       up_t + 141) == KEY_NONE);
		CHECK(key_at(&woke, false, true, true, up_t + 200) == KEY_PRESS);

		/* A bounce of that release is still one. */
		struct key_state bounce = { 0 };
		CHECK(key_at(&bounce, true, true, false, up_t) == KEY_PRESS);
		CHECK(power_policy_key(&bounce,
				       &(const struct key_input){
					       .irq = true, .awake = true, .edge_ms = up_t + 80 },
				       up_t + 82) == KEY_NONE);
		CHECK(power_policy_key(&bounce,
				       &(const struct key_input){ .down = true,
								  .irq = true,
								  .awake = true,
								  .edge_ms = up_t + 90 },
				       up_t + 91) == KEY_NONE);
		CHECK(key_at(&bounce, false, true, true, up_t + 95) == KEY_NONE);

		/* The interrupt is of the release, the press came while it was
		 * masked. */
		const uint32_t stale[] = { up_t - 5, up_t };
		for (unsigned j = 0; j < ARRAY_SIZE(stale); j++) {
			struct key_state old = key_slept(up_t);
			CHECK(power_policy_key(&old,
					       &(const struct key_input){ .down = true,
									  .irq = true,
									  .edge_ms = stale[j] },
					       up_t + 136) == KEY_PRESS);
		}

		/* A tap known by the time of its press, let go as the key is
		 * read: the interrupt of that release does nothing. */
		struct key_state late = key_slept(up_t);
		CHECK(power_policy_key(
			      &late, &(const struct key_input){ .irq = true, .edge_ms = up_t + 60 },
			      up_t + 136) == KEY_PRESS);
		struct key_state later = late;
		CHECK(power_policy_key(&late,
				       &(const struct key_input){
					       .irq = true, .awake = true, .edge_ms = up_t + 137 },
				       up_t + 214) == KEY_NONE);
		CHECK(power_policy_key(&later,
				       &(const struct key_input){
					       .irq = true,
					       .awake = true,
					       .edge_ms = up_t + 136 + KEY_RELEASE_IRQ_MS - 1 },
				       up_t + 214) == KEY_NONE);

		/* Held, with an interrupt from before the key was read down. */
		struct key_state held = { 0 };
		CHECK(key_at(&held, true, true, true, up_t) == KEY_NONE);
		CHECK(power_policy_key(&held,
				       &(const struct key_input){
					       .irq = true, .awake = true, .edge_ms = up_t - 1 },
				       up_t + 90) == KEY_PRESS);
		CHECK(power_policy_key(
			      &held, &(const struct key_input){ .irq = true, .edge_ms = up_t + 91 },
			      up_t + 226) == KEY_NONE);
	}
}

static void key_rapid(void)
{
	struct key_state state = { 0 };
	bool awake = true;
	for (uint32_t i = 0; i < 10; i++) {
		uint32_t down_t = 1000 + i * 140;
		CHECK(key_at(&state, true, true, awake, down_t) == (awake ? KEY_NONE : KEY_PRESS));
		CHECK(key_at(&state, false, true, true, down_t + 60) ==
		      (awake ? KEY_PRESS : KEY_NONE));
		awake = !awake;
	}
}

static void low_battery(void)
{
	bool warned = false;
	CHECK(!power_policy_low_battery(&warned, 50, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PERCENT + 1, false));
	CHECK(power_policy_low_battery(&warned, LOW_BATTERY_PERCENT, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PERCENT - 1, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PERCENT, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PERCENT + 1, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_PERCENT, false));
	CHECK(!power_policy_low_battery(&warned, 10, true));
	CHECK(power_policy_low_battery(&warned, 10, false));
	CHECK(!power_policy_low_battery(&warned, LOW_BATTERY_END_PERCENT, false));
	CHECK(power_policy_low_battery(&warned, LOW_BATTERY_PERCENT, false));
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
	charger_limit();
	charger_limit_plugged();
	charger_no_limit();
	charger_limit_unplug();
	touches();
	keys();
	key_bounce();
	key_edges();
	key_slow_pass();
	key_late_release();
	key_rapid();
	nightstand();
	peek();
	light();
	timeout();
	requests();
	charger();
	low_battery();
	cable();
	attached();
	if (failures)
		return 1;
	puts("power_test: ok");
	return 0;
}
