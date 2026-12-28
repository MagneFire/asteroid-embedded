/* Off the wrist and on a shelf, with fake time. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "off_wrist.h"
#include "check.h"

#define IDLE OFF_WRIST_STILL_MS
#define DEEP OFF_WRIST_DEEP_MS

static const struct off_wrist_input asleep_input = { .enabled = true,
						     .idle_ms = IDLE,
						     .deep_ms = DEEP };
static const struct off_wrist_input awake_input = { .enabled = true,
						    .awake = true,
						    .idle_ms = IDLE,
						    .deep_ms = DEEP };
static const struct off_wrist_input disabled_input = { .idle_ms = IDLE, .deep_ms = DEEP };
static const struct off_wrist_input charging_input = { .enabled = true,
						       .charging = true,
						       .idle_ms = IDLE,
						       .deep_ms = DEEP };
static const struct off_wrist_input awake_charging_input = { .enabled = true,
							     .awake = true,
							     .charging = true,
							     .idle_ms = IDLE,
							     .deep_ms = DEEP };
static const struct off_wrist_input disabled_charging_input = { .charging = true,
								.idle_ms = IDLE,
								.deep_ms = DEEP };
static const struct off_wrist_input short_input = { .enabled = true,
						    .idle_ms = 1000,
						    .deep_ms = 3000 };
static const struct off_wrist_input short_charging_input = { .enabled = true,
							     .charging = true,
							     .idle_ms = 1000,
							     .deep_ms = 2000 };
static const struct off_wrist_input late_idle_input = { .enabled = true,
							.idle_ms = 600000,
							.deep_ms = 60000 };

static enum off_wrist_state asleep(struct off_wrist *s, uint32_t now)
{
	return off_wrist_step(s, &asleep_input, now);
}

static uint32_t next(const struct off_wrist *s, uint32_t now)
{
	return off_wrist_get_next_ms(s, &asleep_input, now);
}

/* Still, idle after the first timeout and deep after the second; only
 * activity brings it back. */
static void tiers(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 1000);
	CHECK(asleep(&s, 1000) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 1000) == IDLE);
	CHECK(asleep(&s, 1000 + IDLE - 1) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 1000 + IDLE - 1) == 1);
	CHECK(asleep(&s, 1000 + IDLE) == OFF_WRIST_IDLE);
	CHECK(next(&s, 1000 + IDLE) == DEEP - IDLE);
	CHECK(asleep(&s, 1000 + DEEP - 1) == OFF_WRIST_IDLE);
	CHECK(asleep(&s, 1000 + DEEP) == OFF_WRIST_DEEP);
	CHECK(next(&s, 1000 + DEEP) == UINT32_MAX);
	/* Days later it is still on the shelf. */
	CHECK(asleep(&s, 1000 + 40 * DEEP) == OFF_WRIST_DEEP);
	off_wrist_activity(&s, 2 * DEEP);
	CHECK(s.state == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, 2 * DEEP + IDLE - 1) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, 2 * DEEP + IDLE) == OFF_WRIST_IDLE);
	/* Overdue deadlines come at once. */
	off_wrist_init(&s, 0);
	CHECK(next(&s, 2 * IDLE) == 1);
}

/* The still time counts across the wrap of the clock. */
static void wrap(void)
{
	struct off_wrist s;
	uint32_t t0 = UINT32_MAX - 1000;
	off_wrist_init(&s, t0);
	CHECK(asleep(&s, t0 + 500) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, t0 + 2000) == IDLE - 2000);
	CHECK(asleep(&s, t0 + IDLE - 1) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, t0 + IDLE) == OFF_WRIST_IDLE);
	CHECK(asleep(&s, t0 + DEEP) == OFF_WRIST_DEEP);
	/* A deep state outlives a still time that wrapped all the way. */
	CHECK(asleep(&s, t0 + 5) == OFF_WRIST_DEEP);
}

/* Awake or turned off it stays active, and the still time starts over
 * from then. */
static void held(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	CHECK(asleep(&s, IDLE) == OFF_WRIST_IDLE);
	CHECK(off_wrist_step(&s, &awake_input, IDLE + 10) == OFF_WRIST_ACTIVE);
	CHECK(off_wrist_get_next_ms(&s, &awake_input, IDLE + 10) == UINT32_MAX);
	CHECK(asleep(&s, 2 * IDLE) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, 2 * IDLE + 10) == OFF_WRIST_IDLE);

	off_wrist_init(&s, 0);
	CHECK(off_wrist_step(&s, &disabled_input, DEEP) == OFF_WRIST_ACTIVE);
	CHECK(off_wrist_get_next_ms(&s, &disabled_input, DEEP) == UINT32_MAX);
	/* Turned on, it starts from when it was last off. */
	CHECK(asleep(&s, DEEP + 1) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, DEEP + 1) == IDLE - 1);

	/* Shorter timeouts, as the console sets them. */
	off_wrist_init(&s, 0);
	CHECK(off_wrist_step(&s, &short_input, 1000) == OFF_WRIST_IDLE);
	CHECK(off_wrist_get_next_ms(&s, &short_input, 1000) == 2000);
	CHECK(off_wrist_step(&s, &short_input, 3000) == OFF_WRIST_DEEP);
}

static enum off_wrist_state charging(struct off_wrist *wrist, uint32_t now)
{
	return off_wrist_step(wrist, &charging_input, now);
}

static uint32_t charging_next(const struct off_wrist *wrist, uint32_t now)
{
	return off_wrist_get_next_ms(wrist, &charging_input, now);
}

/* Asleep on the charger it is idle at once and deep a while later. */
static void charger(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	CHECK(charging_next(&wrist, 1000) == 1);
	CHECK(charging(&wrist, 1000) == OFF_WRIST_IDLE && !strcmp(wrist.cause, "charger"));
	CHECK(charging_next(&wrist, 1000) == OFF_WRIST_CHARGE_MS);
	uint32_t deep = 1000 + OFF_WRIST_CHARGE_MS;
	CHECK(charging(&wrist, deep - 1) == OFF_WRIST_IDLE);
	CHECK(charging(&wrist, deep) == OFF_WRIST_DEEP && !strcmp(wrist.cause, "charger"));
	CHECK(charging_next(&wrist, deep) == UINT32_MAX);
	/* Past the signed half of the clock and its wrap. */
	CHECK(charging(&wrist, deep + (1u << 31)) == OFF_WRIST_DEEP);
	CHECK(charging(&wrist, 500) == OFF_WRIST_DEEP);

	/* A bump, steps, a touch or the wear sensor does not bring it back. */
	int16_t flat[3] = { 0, 0, 1000 }, tilted[3] = { 300, 0, 950 };
	off_wrist_accel(&wrist, flat, 600);
	CHECK(off_wrist_accel(&wrist, tilted, 700));
	off_wrist_motion(&wrist, 800);
	off_wrist_steps(&wrist, 1, 900);
	off_wrist_steps(&wrist, 2, 1000);
	off_wrist_activity(&wrist, 1100);
	off_wrist_hw(&wrist, 0, 1200);
	off_wrist_hw(&wrist, 1, 1300);
	CHECK(wrist.state == OFF_WRIST_DEEP && charging(&wrist, 1400) == OFF_WRIST_DEEP);
	CHECK(!off_wrist_is_wake_worn(&wrist, "tilt", 1400));
	CHECK(off_wrist_is_wake_worn(&wrist, "key", 1400));

	/* In use it is active, and the time to deep starts over after. */
	CHECK(off_wrist_step(&wrist, &awake_charging_input, 2000) == OFF_WRIST_ACTIVE);
	CHECK(off_wrist_get_next_ms(&wrist, &awake_charging_input, 2000) == UINT32_MAX);
	CHECK(charging_next(&wrist, 2001) == 1);
	CHECK(charging(&wrist, 2010) == OFF_WRIST_IDLE);
	CHECK(charging_next(&wrist, 2010) == OFF_WRIST_CHARGE_MS - 10);

	/* Turned off, the charger does nothing either. */
	CHECK(off_wrist_step(&wrist, &disabled_charging_input, 3000) == OFF_WRIST_ACTIVE);

	/* A deep time shorter than that is used. */
	off_wrist_init(&wrist, 0);
	CHECK(off_wrist_step(&wrist, &short_charging_input, 0) == OFF_WRIST_IDLE);
	CHECK(off_wrist_get_next_ms(&wrist, &short_charging_input, 0) == 2000);
	CHECK(off_wrist_step(&wrist, &short_charging_input, 2000) == OFF_WRIST_DEEP);
}

/* Off the charger it is active at once, and what the wear sensor read
 * there does not count. */
static void unplug(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	off_wrist_hw(&wrist, 0, 0);
	off_wrist_no_contact(&wrist, 0);
	CHECK(charging(&wrist, OFF_WRIST_CHARGE_MS) == OFF_WRIST_IDLE);
	uint32_t out = 2 * OFF_WRIST_CHARGE_MS;
	CHECK(charging(&wrist, out) == OFF_WRIST_DEEP);
	CHECK(next(&wrist, out + 1) == 1);
	CHECK(asleep(&wrist, out + 1) == OFF_WRIST_ACTIVE && !wrist.cause && !wrist.no_contact);
	CHECK(wrist.still_since == out + 1 && next(&wrist, out + 1) == OFF_WRIST_HW_MS);
	CHECK(asleep(&wrist, out + OFF_WRIST_HW_MS) == OFF_WRIST_ACTIVE);
	/* Left on the table, the sensor has the last word. */
	CHECK(asleep(&wrist, out + 1 + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	CHECK(!strcmp(wrist.cause, "wear sensor"));

	/* Deep on a shelf, the charger starts over from idle. */
	off_wrist_init(&wrist, 0);
	CHECK(asleep(&wrist, DEEP) == OFF_WRIST_DEEP);
	CHECK(charging(&wrist, DEEP + 10) == OFF_WRIST_IDLE);
}

/* With a computer on the cable the radio is kept. */
static void computer(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	wrist.usb_host = true;
	CHECK(charging(&wrist, 0) == OFF_WRIST_IDLE);
	CHECK(charging_next(&wrist, 0) == UINT32_MAX);
	CHECK(charging(&wrist, 2 * OFF_WRIST_CHARGE_MS) == OFF_WRIST_IDLE);
	/* Once it is gone the time to deep starts. */
	wrist.usb_host = false;
	CHECK(charging(&wrist, 2 * OFF_WRIST_CHARGE_MS + 1) == OFF_WRIST_IDLE);
	CHECK(charging_next(&wrist, 2 * OFF_WRIST_CHARGE_MS + 1) == OFF_WRIST_CHARGE_MS - 1);
	CHECK(charging(&wrist, 3 * OFF_WRIST_CHARGE_MS - 1) == OFF_WRIST_IDLE);
	CHECK(charging(&wrist, 3 * OFF_WRIST_CHARGE_MS) == OFF_WRIST_DEEP);
	/* One that starts up later. */
	wrist.usb_host = true;
	CHECK(charging(&wrist, 5 * OFF_WRIST_CHARGE_MS) == OFF_WRIST_IDLE);
	wrist.usb_host = false;
	CHECK(charging(&wrist, 5 * OFF_WRIST_CHARGE_MS + 1) == OFF_WRIST_IDLE);
}

/* Without a sensor only the charger tells that it is not worn. */
static void no_sensor(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	wrist.no_sensor = true;
	CHECK(asleep(&wrist, 2 * DEEP) == OFF_WRIST_ACTIVE && next(&wrist, 2 * DEEP) == UINT32_MAX);
	CHECK(charging(&wrist, 2 * DEEP) == OFF_WRIST_IDLE);
	CHECK(charging(&wrist, 2 * DEEP + OFF_WRIST_CHARGE_MS) == OFF_WRIST_DEEP);
	CHECK(asleep(&wrist, 3 * DEEP) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&wrist, 4 * DEEP) == OFF_WRIST_ACTIVE);
}

/* A changed step count is activity, the same one or none is not. */
static void steps(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	off_wrist_steps(&s, UINT32_MAX, 100);
	CHECK(!s.have_steps);
	off_wrist_steps(&s, 500, IDLE - 10);
	CHECK(s.still_since == 0);
	off_wrist_steps(&s, 500, IDLE - 5);
	off_wrist_steps(&s, UINT32_MAX, IDLE - 4);
	CHECK(asleep(&s, IDLE) == OFF_WRIST_IDLE);
	off_wrist_steps(&s, 501, IDLE + 100);
	CHECK(s.state == OFF_WRIST_ACTIVE && s.still_since == IDLE + 100);
	CHECK(asleep(&s, IDLE + 200) == OFF_WRIST_ACTIVE);
	CHECK(s.steps == 501);
}

/* Noise around the same reading is still, a tilt or a turn is a
 * movement, at whatever scale the sensor reads. */
static void accel(void)
{
	static const int scales[] = { 1, 2, 16 };
	for (unsigned k = 0; k < ARRAY_SIZE(scales); k++) {
		int m = scales[k];
		struct off_wrist s;
		off_wrist_init(&s, 0);
		/* Flat on a table at 1000 mg, the first sample is the
		 * reference. */
		int16_t flat[3] = { (int16_t)(10 * m), (int16_t)(-5 * m), (int16_t)(1000 * m) };
		CHECK(!off_wrist_accel(&s, flat, 10));
		CHECK(s.have_ref && s.still_since == 0);
		static const int16_t noise[][3] = {
			{ 20, -5, 1000 },
			{ 5, 10, 995 },
			{ -10, -20, 1010 },
			{ 30, 25, 985 },
		};
		for (unsigned i = 0; i < ARRAY_SIZE(noise); i++) {
			int16_t v[3] = { (int16_t)(noise[i][0] * m), (int16_t)(noise[i][1] * m),
					 (int16_t)(noise[i][2] * m) };
			CHECK(!off_wrist_accel(&s, v, 100 + i));
			CHECK(s.moved_pm <= OFF_WRIST_MOVED_PM);
		}
		CHECK(s.ref[2] == 1000 * m);
		CHECK(asleep(&s, IDLE) == OFF_WRIST_IDLE);
		/* Tilted by about 10 degrees: picked up. */
		int16_t tilted[3] = { (int16_t)(180 * m), (int16_t)(-5 * m), (int16_t)(985 * m) };
		CHECK(off_wrist_accel(&s, tilted, IDLE + 50));
		CHECK(s.state == OFF_WRIST_ACTIVE && s.still_since == IDLE + 50);
		CHECK(s.ref[0] == 180 * m && s.moved_pm > OFF_WRIST_MOVED_PM);
		/* The new reference holds from then. */
		CHECK(!off_wrist_accel(&s, tilted, IDLE + 60));
		CHECK(s.moved_pm == 0);
		/* Turned over. */
		int16_t over[3] = { (int16_t)(10 * m), (int16_t)(-5 * m), (int16_t)(-1000 * m) };
		CHECK(off_wrist_accel(&s, over, IDLE + 70));
	}
	/* A slow drift adds up against the reference. */
	struct off_wrist s;
	off_wrist_init(&s, 0);
	int16_t v[3] = { 0, 0, 1000 };
	off_wrist_accel(&s, v, 0);
	bool moved = false;
	for (int i = 1; i <= 10 && !moved; i++) {
		v[0] = (int16_t)(15 * i);
		moved = off_wrist_accel(&s, v, (uint32_t)i);
	}
	CHECK(moved && v[0] > 15);
	/* A zero reference is measured against the floor, not divided by. */
	off_wrist_init(&s, 0);
	int16_t zero[3] = { 0, 0, 0 }, tiny[3] = { 1, 0, 2 }, g[3] = { 0, 0, 1000 };
	CHECK(!off_wrist_accel(&s, zero, 1));
	CHECK(!off_wrist_accel(&s, tiny, 2));
	CHECK(off_wrist_accel(&s, g, 3));
	/* The extremes do not overflow. */
	off_wrist_init(&s, 0);
	int16_t lo[3] = { -32768, -32768, -32768 }, hi[3] = { 32767, 32767, 32767 };
	off_wrist_accel(&s, lo, 1);
	CHECK(off_wrist_accel(&s, hi, 2));
	CHECK(s.moved_pm >= 1999 && s.moved_pm <= 2000);
}

/* The wear sensor: off the wrist for OFF_WRIST_HW_MS is idle at once,
 * on it is active at once, unknown changes nothing. Worn and still for
 * the deep time it is idle all the same. */
static void wear(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	CHECK(s.sensor_worn == -1);
	off_wrist_hw(&s, -1, 100);
	CHECK(asleep(&s, 200) == OFF_WRIST_ACTIVE);
	off_wrist_hw(&s, 0, 1000);
	CHECK(next(&s, 1000) == OFF_WRIST_HW_MS);
	off_wrist_hw(&s, 0, 3000);
	CHECK(asleep(&s, 1000 + OFF_WRIST_HW_MS - 1) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 1000 + OFF_WRIST_HW_MS - 1) == 1);
	CHECK(asleep(&s, 1000 + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	/* Then deep after the still time, from the last activity. */
	CHECK(next(&s, 1000 + OFF_WRIST_HW_MS) == DEEP - 1000 - OFF_WRIST_HW_MS);
	CHECK(asleep(&s, DEEP) == OFF_WRIST_DEEP);
	off_wrist_hw(&s, 1, DEEP + 10);
	CHECK(s.state == OFF_WRIST_ACTIVE && s.still_since == DEEP + 10);
	/* Worn, it stays active past the idle time: asleep in bed. */
	CHECK(asleep(&s, DEEP + IDLE + 10) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, DEEP + IDLE + 10) == DEEP - IDLE);
	CHECK(asleep(&s, 2 * DEEP + 9) == OFF_WRIST_ACTIVE);
	/* Not a move for the deep time: a damp desk, idle but no deeper. */
	CHECK(asleep(&s, 2 * DEEP + 10) == OFF_WRIST_IDLE);
	CHECK(next(&s, 2 * DEEP + 10) == UINT32_MAX);
	CHECK(asleep(&s, 5 * DEEP) == OFF_WRIST_IDLE);
	/* A step is still activity. */
	off_wrist_steps(&s, 10, 5 * DEEP);
	off_wrist_steps(&s, 11, 5 * DEEP + 1);
	CHECK(asleep(&s, 5 * DEEP + 2) == OFF_WRIST_ACTIVE);
	/* Off again, deep once the still time is up. */
	off_wrist_hw(&s, 0, 5 * DEEP + 1000);
	CHECK(asleep(&s, 5 * DEEP + 1000 + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	CHECK(asleep(&s, 6 * DEEP + 1) == OFF_WRIST_DEEP);
	/* A blip off shorter than the debounce does nothing. */
	off_wrist_init(&s, 0);
	off_wrist_hw(&s, 1, 0);
	off_wrist_hw(&s, 0, 1000);
	off_wrist_hw(&s, 1, 2000);
	CHECK(asleep(&s, 1000 + OFF_WRIST_HW_MS) == OFF_WRIST_ACTIVE);
	/* Off the wrist while awake: idle once asleep past the debounce. */
	off_wrist_init(&s, 0);
	off_wrist_hw(&s, 0, 0);
	CHECK(off_wrist_step(&s, &awake_input, OFF_WRIST_HW_MS) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, OFF_WRIST_HW_MS + 1) == OFF_WRIST_IDLE);
	/* Not enabled: the sensor is ignored. */
	off_wrist_init(&s, 0);
	off_wrist_hw(&s, 0, 0);
	CHECK(off_wrist_step(&s, &disabled_input, OFF_WRIST_HW_MS) == OFF_WRIST_ACTIVE);
	CHECK(off_wrist_get_next_ms(&s, &disabled_input, OFF_WRIST_HW_MS) == UINT32_MAX);
}

/* A cause fed in with a clock a little ahead of the pass's is no
 * still time at all, not nearly 50 days of it. */
static void behind(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	off_wrist_activity(&s, 10005);
	CHECK(asleep(&s, 10000) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 10000) == IDLE);
	CHECK(asleep(&s, 10005 + IDLE) == OFF_WRIST_IDLE);
	/* The same for the wear sensor's debounce. */
	off_wrist_init(&s, 0);
	off_wrist_hw(&s, 0, 20005);
	CHECK(asleep(&s, 20000) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 20000) == OFF_WRIST_HW_MS);
	CHECK(asleep(&s, 20005 + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
}

/* Once the sensor finds the watch off, a nudge on the table does not
 * bring it back; use, a step or the sensor does. */
static void hw_off_noise(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	int16_t flat[3] = { 0, 0, 1000 }, tilted[3] = { 300, 0, 950 };
	off_wrist_steps(&s, 100, 0);
	off_wrist_accel(&s, flat, 0);
	off_wrist_hw(&s, 0, 1000);
	/* While it debounces, a movement still counts. */
	CHECK(off_wrist_accel(&s, tilted, 2000));
	CHECK(s.still_since == 2000);
	CHECK(asleep(&s, 1000 + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	CHECK(off_wrist_accel(&s, flat, OFF_WRIST_HW_MS + 7100));
	CHECK(s.state == OFF_WRIST_IDLE && s.still_since == 2000);
	CHECK(asleep(&s, OFF_WRIST_HW_MS + 7200) == OFF_WRIST_IDLE);
	/* Deep from the last movement before the sensor's word. */
	CHECK(asleep(&s, 2000 + DEEP) == OFF_WRIST_DEEP);
	/* A key press is use. */
	off_wrist_activity(&s, 2000 + DEEP + 10);
	CHECK(s.state == OFF_WRIST_ACTIVE);
	/* Put back on, the sensor says so. */
	off_wrist_init(&s, 0);
	off_wrist_hw(&s, 0, 0);
	CHECK(asleep(&s, OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	off_wrist_hw(&s, 1, OFF_WRIST_HW_MS + 10000);
	CHECK(s.state == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, OFF_WRIST_HW_MS + 10000 + IDLE) == OFF_WRIST_ACTIVE);
}

/* Walking with the sensor wrongly reading off: each step puts it back
 * and starts the sensor's time over, so it never stays idle. */
static void hw_off_walking(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	off_wrist_steps(&s, 100, 0);
	off_wrist_hw(&s, 0, 0);
	uint32_t t = 0, n = 100;
	for (unsigned i = 0; i < 20; i++) {
		t += OFF_WRIST_HW_MS - 1000;
		off_wrist_steps(&s, ++n, t);
		CHECK(asleep(&s, t + OFF_WRIST_HW_MS - 1) == OFF_WRIST_ACTIVE);
	}
	CHECK(next(&s, t) == OFF_WRIST_HW_MS);
	/* Idle once the steps stop and the sensor holds for its time. */
	CHECK(asleep(&s, t + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	off_wrist_steps(&s, ++n, t + OFF_WRIST_HW_MS + 10);
	CHECK(s.state == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, t + OFF_WRIST_HW_MS + 20) == OFF_WRIST_ACTIVE);
}

/* Unknown in between starts the debounce over. */
static void hw_unknown(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	off_wrist_hw(&s, 0, 1000);
	off_wrist_hw(&s, -1, 3000);
	CHECK(asleep(&s, 1000 + OFF_WRIST_HW_MS) == OFF_WRIST_ACTIVE);
	off_wrist_hw(&s, 0, 4000);
	CHECK(asleep(&s, 4000 + OFF_WRIST_HW_MS - 1) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 4000 + OFF_WRIST_HW_MS - 1) == 1);
	CHECK(asleep(&s, 4000 + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
}

/* No skin under the heart rate sensor: idle once still for
 * OFF_WRIST_NO_CONTACT_MS, not the whole idle time; a watch that moves
 * stays active. */
static void no_contact(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	/* Still long enough already: idle at once. */
	off_wrist_no_contact(&s, OFF_WRIST_NO_CONTACT_MS);
	CHECK(next(&s, OFF_WRIST_NO_CONTACT_MS) == 1);
	CHECK(asleep(&s, OFF_WRIST_NO_CONTACT_MS) == OFF_WRIST_IDLE);
	CHECK(next(&s, OFF_WRIST_NO_CONTACT_MS) == DEEP - OFF_WRIST_NO_CONTACT_MS);
	off_wrist_steps(&s, 5, 2 * OFF_WRIST_NO_CONTACT_MS);
	off_wrist_steps(&s, 6, 2 * OFF_WRIST_NO_CONTACT_MS + 1);
	CHECK(s.state == OFF_WRIST_ACTIVE && !s.no_contact);
	CHECK(asleep(&s, 3 * OFF_WRIST_NO_CONTACT_MS) == OFF_WRIST_ACTIVE);
	/* Moved just before: idle only once it has been still that long. */
	off_wrist_init(&s, 0);
	off_wrist_activity(&s, 1000);
	off_wrist_no_contact(&s, 2000);
	CHECK(asleep(&s, 2000) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 2000) == OFF_WRIST_NO_CONTACT_MS - 1000);
	CHECK(asleep(&s, 1000 + OFF_WRIST_NO_CONTACT_MS - 1) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, 1000 + OFF_WRIST_NO_CONTACT_MS) == OFF_WRIST_IDLE);
	/* Worn and moving with a loose strap: a movement ends the hint. */
	off_wrist_init(&s, 0);
	int16_t a[3] = { 0, 0, 1000 }, b[3] = { 300, 0, 950 };
	off_wrist_accel(&s, a, 0);
	off_wrist_no_contact(&s, 10000);
	CHECK(off_wrist_accel(&s, b, 60000));
	CHECK(!s.no_contact);
	CHECK(asleep(&s, 60000 + OFF_WRIST_NO_CONTACT_MS) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, 60000 + OFF_WRIST_NO_CONTACT_MS) == IDLE - OFF_WRIST_NO_CONTACT_MS);
	/* A shorter idle time than the hint's is kept. */
	off_wrist_init(&s, 0);
	off_wrist_no_contact(&s, 0);
	CHECK(off_wrist_step(&s, &short_input, 1000) == OFF_WRIST_IDLE);
	/* Awake, the hint is dropped. */
	off_wrist_no_contact(&s, 5000);
	CHECK(off_wrist_step(&s, &awake_input, 5000) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, 6000) == OFF_WRIST_ACTIVE);
	/* Worn by the wear sensor, it is overruled. */
	off_wrist_hw(&s, 1, 7000);
	off_wrist_no_contact(&s, 8000);
	CHECK(asleep(&s, 8000) == OFF_WRIST_ACTIVE);
}

/* Turned off while deep it is active at once, and on again it starts
 * over. */
static void disabled_deep(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	CHECK(asleep(&s, DEEP) == OFF_WRIST_DEEP);
	CHECK(off_wrist_step(&s, &disabled_input, DEEP + 10) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&s, DEEP + 20) == OFF_WRIST_ACTIVE);
	CHECK(next(&s, DEEP + 20) == IDLE - 10);
}

/* A deep time before the idle one: deep at the idle time, not before. */
static void inverted(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	CHECK(off_wrist_get_next_ms(&s, &late_idle_input, 0) == 600000);
	CHECK(off_wrist_step(&s, &late_idle_input, 60000) == OFF_WRIST_ACTIVE);
	CHECK(off_wrist_step(&s, &late_idle_input, 600000) == OFF_WRIST_DEEP);
	CHECK(off_wrist_get_next_ms(&s, &late_idle_input, 600000) == UINT32_MAX);
	/* Idle already, deep comes at once. */
	off_wrist_init(&s, 0);
	CHECK(off_wrist_step(&s, &short_input, 1000) == OFF_WRIST_IDLE);
	CHECK(off_wrist_get_next_ms(&s,
				    &(const struct off_wrist_input){
					    .enabled = true, .idle_ms = 2000, .deep_ms = 500 },
				    1000) == 1000);
}

/* A workout can be still for a long time, but not for good. */
static void workout(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	off_wrist_hw(&wrist, 0, 0);
	CHECK(asleep(&wrist, 1000) == OFF_WRIST_ACTIVE);
	wrist.workout = true;
	CHECK(asleep(&wrist, IDLE) == OFF_WRIST_ACTIVE && off_wrist_is_held_by_workout(&wrist));
	CHECK(next(&wrist, IDLE) == OFF_WRIST_WORKOUT_MS + 1000 - IDLE);
	uint32_t end = 1000 + OFF_WRIST_WORKOUT_MS;
	CHECK(asleep(&wrist, end - 1) == OFF_WRIST_ACTIVE);
	/* The charger ends the hold. */
	CHECK(charging(&wrist, end - 1) == OFF_WRIST_IDLE && !off_wrist_is_held_by_workout(&wrist));
	CHECK(asleep(&wrist, end) == OFF_WRIST_ACTIVE && !off_wrist_is_held_by_workout(&wrist));
	CHECK(next(&wrist, end) == OFF_WRIST_HW_MS);
	CHECK(asleep(&wrist, end + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	/* Not again once the clock is past its signed half. */
	CHECK(asleep(&wrist, end + (1u << 31)) != OFF_WRIST_ACTIVE);
	/* The next one does. */
	wrist.workout = false;
	off_wrist_hw(&wrist, -1, DEEP * 3);
	off_wrist_activity(&wrist, DEEP * 3);
	CHECK(asleep(&wrist, DEEP * 3) == OFF_WRIST_ACTIVE);
	wrist.workout = true;
	CHECK(asleep(&wrist, DEEP * 3 + 2 * IDLE) == OFF_WRIST_ACTIVE);
	/* Stopped, the still time starts over. */
	wrist.workout = false;
	CHECK(asleep(&wrist, DEEP * 3 + 3 * IDLE - 1) == OFF_WRIST_ACTIVE);
	CHECK(asleep(&wrist, DEEP * 3 + 3 * IDLE) == OFF_WRIST_IDLE);
}

/* What took it off the wrist is kept until it is active again. */
static void cause(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	CHECK(!wrist.cause);
	CHECK(asleep(&wrist, IDLE) == OFF_WRIST_IDLE && !strcmp(wrist.cause, "still"));
	CHECK(asleep(&wrist, DEEP) == OFF_WRIST_DEEP && !strcmp(wrist.cause, "still"));
	off_wrist_activity(&wrist, DEEP);
	CHECK(!wrist.cause);
	off_wrist_hw(&wrist, 0, DEEP);
	CHECK(asleep(&wrist, DEEP + OFF_WRIST_HW_MS) == OFF_WRIST_IDLE);
	CHECK(!strcmp(wrist.cause, "wear sensor"));
	/* The hint comes before it has been still for long enough. */
	off_wrist_init(&wrist, 0);
	off_wrist_no_contact(&wrist, 1000);
	CHECK(asleep(&wrist, 1000) == OFF_WRIST_ACTIVE && !wrist.cause);
	CHECK(asleep(&wrist, OFF_WRIST_NO_CONTACT_MS) == OFF_WRIST_IDLE);
	CHECK(!strcmp(wrist.cause, "no contact"));
	CHECK(asleep(&wrist, IDLE) == OFF_WRIST_IDLE && !strcmp(wrist.cause, "no contact"));
	/* A hint after it went idle is not the cause. */
	off_wrist_init(&wrist, 0);
	CHECK(asleep(&wrist, IDLE) == OFF_WRIST_IDLE);
	off_wrist_no_contact(&wrist, IDLE + 1);
	CHECK(asleep(&wrist, IDLE + 1) == OFF_WRIST_IDLE && !strcmp(wrist.cause, "still"));
}

/* Idle counts from when it left active, not from the last step. */
static void idle_since(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	CHECK(asleep(&wrist, IDLE) == OFF_WRIST_IDLE && wrist.idle_since == IDLE);
	CHECK(asleep(&wrist, 2 * IDLE) == OFF_WRIST_IDLE && wrist.idle_since == IDLE);
	off_wrist_activity(&wrist, 2 * IDLE);
	CHECK(asleep(&wrist, 4 * IDLE) == OFF_WRIST_IDLE && wrist.idle_since == 4 * IDLE);
}

/* When the probe takes a sample. */
static void probe(void)
{
	struct off_wrist_probe p = {
		.state = OFF_WRIST_ACTIVE, .allowed = true, .next_state_ms = IDLE, .last = 0
	};
	/* Nothing to keep up: only one a minute before idle. */
	CHECK(!off_wrist_probe_is_due(&p, OFF_WRIST_PROBE_MS));
	CHECK(off_wrist_probe_get_next_ms(&p, 0) == IDLE - OFF_WRIST_CONFIRM_MS);
	p.next_state_ms = OFF_WRIST_CONFIRM_MS;
	CHECK(off_wrist_probe_is_due(&p, IDLE - OFF_WRIST_CONFIRM_MS));
	p.last = IDLE - OFF_WRIST_CONFIRM_MS;
	p.next_state_ms = OFF_WRIST_CONFIRM_MS - 300;
	CHECK(!off_wrist_probe_is_due(&p, p.last + 300));
	CHECK(off_wrist_probe_get_next_ms(&p, p.last + 300) == UINT32_MAX);
	/* Not again once it goes idle, also when it has to wait for steps. */
	p.next_state_ms = 1;
	CHECK(!off_wrist_probe_is_due(&p, p.last + OFF_WRIST_CONFIRM_MS));
	CHECK(!off_wrist_probe_is_due(&p, p.last + OFF_WRIST_CONFIRM_MS + 2 * OFF_WRIST_STEPS_MS));
	/* No skin contact after a long still time: one before it goes idle. */
	CHECK(off_wrist_probe_is_due(&p, p.last + OFF_WRIST_RECENT_MS));
	p.next_state_ms = UINT32_MAX;
	CHECK(!off_wrist_probe_is_due(&p, p.last + IDLE));
	CHECK(off_wrist_probe_get_next_ms(&p, p.last + IDLE) == UINT32_MAX);
	p.last = 0;
	p.next_state_ms = IDLE;
	/* The radio on: one every OFF_WRIST_PROBE_MS. */
	p.timed = true;
	CHECK(!off_wrist_probe_is_due(&p, OFF_WRIST_PROBE_MS - 1));
	CHECK(off_wrist_probe_get_next_ms(&p, 1000) == OFF_WRIST_PROBE_MS - 1000);
	CHECK(off_wrist_probe_is_due(&p, OFF_WRIST_PROBE_MS));
	CHECK(off_wrist_probe_get_next_ms(&p, OFF_WRIST_PROBE_MS) == 1);
	/* Awake, charging or lent: none. */
	p.allowed = false;
	CHECK(!off_wrist_probe_is_due(&p, OFF_WRIST_PROBE_MS));
	CHECK(off_wrist_probe_get_next_ms(&p, OFF_WRIST_PROBE_MS) == UINT32_MAX);
	p.allowed = true;
	/* The always-on face: once a minute, on its own wake. */
	p.ambient = true;
	p.minute = p.last_minute = 7;
	CHECK(!off_wrist_probe_is_due(&p, OFF_WRIST_PROBE_MS));
	CHECK(off_wrist_probe_get_next_ms(&p, OFF_WRIST_PROBE_MS) == UINT32_MAX);
	p.minute = 8;
	CHECK(off_wrist_probe_is_due(&p, 10));
	p.ambient = false;
	/* Idle for a while: one sample a minute before deep, and only one. */
	p.idle_ms = OFF_WRIST_EARLY_MS;
	p.state = OFF_WRIST_IDLE;
	p.timed = false;
	p.last = 0;
	p.next_state_ms = 2 * OFF_WRIST_CONFIRM_MS;
	CHECK(!off_wrist_probe_is_due(&p, IDLE));
	CHECK(off_wrist_probe_get_next_ms(&p, IDLE) == OFF_WRIST_CONFIRM_MS);
	p.next_state_ms = OFF_WRIST_CONFIRM_MS;
	CHECK(off_wrist_probe_is_due(&p, IDLE));
	p.last = IDLE;
	p.next_state_ms = OFF_WRIST_CONFIRM_MS - 300;
	CHECK(!off_wrist_probe_is_due(&p, IDLE + 300));
	CHECK(off_wrist_probe_get_next_ms(&p, IDLE + 300) == UINT32_MAX);
	/* Idle with nothing else to notice a pick-up: every few minutes. */
	p.next_state_ms = DEEP;
	p.sparse = true;
	CHECK(!off_wrist_probe_is_due(&p, IDLE + 1000));
	CHECK(off_wrist_probe_get_next_ms(&p, IDLE + 1000) == OFF_WRIST_PROBE_MS - 1000);
	CHECK(off_wrist_probe_is_due(&p, IDLE + OFF_WRIST_PROBE_MS));
	/* The first hour the same with a tilt to notice it. */
	p.sparse = false;
	CHECK(!off_wrist_probe_is_due(&p, IDLE + OFF_WRIST_PROBE_MS));
	CHECK(off_wrist_probe_get_next_ms(&p, IDLE + 1000) == DEEP - OFF_WRIST_CONFIRM_MS);
	p.idle_ms = OFF_WRIST_EARLY_MS - 1;
	CHECK(off_wrist_probe_get_next_ms(&p, IDLE + 1000) == OFF_WRIST_PROBE_MS - 1000);
	CHECK(off_wrist_probe_is_due(&p, IDLE + OFF_WRIST_PROBE_MS));
	/* Deep: none. */
	p.state = OFF_WRIST_DEEP;
	CHECK(!off_wrist_probe_is_due(&p, IDLE + OFF_WRIST_PROBE_MS));
	CHECK(off_wrist_probe_get_next_ms(&p, IDLE + OFF_WRIST_PROBE_MS) == UINT32_MAX);
}

/* The first sample is the reference, not a movement from zero. */
static void first_sample(void)
{
	struct off_wrist s;
	off_wrist_init(&s, 0);
	int16_t g[3] = { 0, 0, 1000 };
	CHECK(!off_wrist_accel(&s, g, 5));
	CHECK(s.moved_pm == 0);
}

static void wake_worn(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	CHECK(off_wrist_is_wake_worn(&wrist, "touch", 0));
	CHECK(off_wrist_is_wake_worn(&wrist, "tilt", 0));
	CHECK(off_wrist_is_wake_worn(&wrist, "key", 0));
	CHECK(off_wrist_is_wake_worn(&wrist, "other", 0));
	CHECK(!off_wrist_is_wake_worn(&wrist, "notification", 0));
	CHECK(!off_wrist_is_wake_worn(&wrist, "alarm", 0));
	CHECK(!off_wrist_is_wake_worn(&wrist, "pairing", 0));
	CHECK(off_wrist_is_wake_worn(&wrist, "companion", 0));
}

/* A tilt is a movement: found off by the wear sensor it does not count,
 * nor does the wake it gives. */
static void tilt(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	CHECK(asleep(&wrist, IDLE) == OFF_WRIST_IDLE);
	off_wrist_motion(&wrist, IDLE + 10);
	CHECK(wrist.state == OFF_WRIST_ACTIVE && wrist.still_since == IDLE + 10);

	off_wrist_init(&wrist, 0);
	off_wrist_hw(&wrist, 0, 1000);
	CHECK(!off_wrist_is_hw_off(&wrist, OFF_WRIST_HW_MS + 999));
	CHECK(off_wrist_is_wake_worn(&wrist, "tilt", OFF_WRIST_HW_MS + 999));
	uint32_t off = 1000 + OFF_WRIST_HW_MS;
	CHECK(asleep(&wrist, off) == OFF_WRIST_IDLE && off_wrist_is_hw_off(&wrist, off));
	off_wrist_motion(&wrist, off + 10);
	CHECK(wrist.state == OFF_WRIST_IDLE && wrist.still_since == 0);
	CHECK(!off_wrist_is_wake_worn(&wrist, "tilt", off + 10));
	CHECK(off_wrist_is_wake_worn(&wrist, "touch", off + 10));
	CHECK(off_wrist_is_wake_worn(&wrist, "key", off + 10));
	/* Put on again, it counts. */
	off_wrist_hw(&wrist, 1, off + 20);
	CHECK(off_wrist_is_wake_worn(&wrist, "tilt", off + 30));
}

/* Waiting for a probe's sample: one look at 200 ms, then each 100 ms to 400. */
static void probe_wait(void)
{
	uint32_t t = 0xfffffff0u, wakes = 0;
	for (uint32_t now = t; !off_wrist_probe_is_expired(t, now); wakes++)
		now += off_wrist_probe_get_wait_ms(t, now);
	CHECK(wakes == 3);
	CHECK(off_wrist_probe_get_wait_ms(t, t) == OFF_WRIST_PROBE_FIRST_MS);
	CHECK(off_wrist_probe_get_wait_ms(t, t + 50) == 150);
	CHECK(off_wrist_probe_get_wait_ms(t, t + 200) == 100);
	CHECK(off_wrist_probe_get_wait_ms(t, t + 350) == 50);
	CHECK(!off_wrist_probe_is_expired(t, t + OFF_WRIST_PROBE_WAIT_MS - 1));
	CHECK(off_wrist_probe_get_wait_ms(t, t + OFF_WRIST_PROBE_WAIT_MS) == 1);
}

static void steps_held(void)
{
	struct off_wrist wrist;
	off_wrist_init(&wrist, 0);
	wrist.steps_held = true;
	uint32_t ask = IDLE - OFF_WRIST_STEPS_MS;
	CHECK(next(&wrist, 0) == ask);
	CHECK(asleep(&wrist, ask - 1) == OFF_WRIST_ACTIVE && !off_wrist_take_ask_steps(&wrist));
	CHECK(asleep(&wrist, ask) == OFF_WRIST_ACTIVE && off_wrist_take_ask_steps(&wrist));
	CHECK(!off_wrist_take_ask_steps(&wrist) && next(&wrist, ask) == OFF_WRIST_STEPS_MS);
	/* Steps start the time over, and it is asked again before the next state. */
	off_wrist_steps(&wrist, 10, ask + 100);
	off_wrist_steps(&wrist, 11, ask + 100);
	CHECK(asleep(&wrist, IDLE) == OFF_WRIST_ACTIVE && !off_wrist_take_ask_steps(&wrist));
	CHECK(next(&wrist, IDLE) == IDLE + ask + 100 - IDLE - OFF_WRIST_STEPS_MS);
	uint32_t second = 2 * ask + 100;
	CHECK(asleep(&wrist, second) == OFF_WRIST_ACTIVE && off_wrist_take_ask_steps(&wrist));
	uint32_t idle = second + OFF_WRIST_STEPS_MS;
	CHECK(asleep(&wrist, idle) == OFF_WRIST_IDLE && !off_wrist_take_ask_steps(&wrist));
	CHECK(next(&wrist, idle) == DEEP - IDLE - OFF_WRIST_STEPS_MS);

	/* A pass that comes late asks first and waits for the answer. */
	off_wrist_init(&wrist, 0);
	wrist.steps_held = true;
	CHECK(next(&wrist, DEEP) == 1);
	CHECK(asleep(&wrist, DEEP) == OFF_WRIST_ACTIVE && off_wrist_take_ask_steps(&wrist));
	CHECK(next(&wrist, DEEP) == OFF_WRIST_STEPS_MS);
	CHECK(asleep(&wrist, DEEP + OFF_WRIST_STEPS_MS) == OFF_WRIST_DEEP);
	CHECK(next(&wrist, DEEP + OFF_WRIST_STEPS_MS) == UINT32_MAX);

	/* As does one without skin contact. */
	off_wrist_init(&wrist, 0);
	wrist.steps_held = true;
	off_wrist_no_contact(&wrist, 0);
	uint32_t late = 2 * OFF_WRIST_NO_CONTACT_MS;
	CHECK(asleep(&wrist, late) == OFF_WRIST_ACTIVE && off_wrist_take_ask_steps(&wrist));
	off_wrist_steps(&wrist, 1, late);
	off_wrist_steps(&wrist, 2, late + 50);
	CHECK(asleep(&wrist, late + OFF_WRIST_STEPS_MS) == OFF_WRIST_ACTIVE);

	/* The charger does not wait for them. */
	CHECK(charging(&wrist, 2 * late) == OFF_WRIST_IDLE && !off_wrist_take_ask_steps(&wrist));
	CHECK(charging(&wrist, 2 * late + OFF_WRIST_CHARGE_MS) == OFF_WRIST_DEEP);
}

int main(void)
{
	tiers();
	wrap();
	held();
	charger();
	unplug();
	computer();
	no_sensor();
	steps();
	accel();
	wear();
	behind();
	hw_off_noise();
	hw_unknown();
	hw_off_walking();
	no_contact();
	disabled_deep();
	inverted();
	workout();
	cause();
	idle_since();
	probe();
	probe_wait();
	first_sample();
	wake_worn();
	tilt();
	steps_held();
	if (failures)
		return 1;
	puts("off_wrist_test: ok");
	return 0;
}
