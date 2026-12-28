#include <stdio.h>
#include "asteroid.h"
#include "board/board.h"
#include "hrlog.h"
#include "power_policy.h"
#include "settings.h"
#include "input/touch.h"
#include "sensors/hub.h"
#include "sensors/service.h"
#include "check.h"

static struct board test_board;
const struct board *board = &test_board;
bool board_assumed;

static struct device_state got_now, got_was;
static unsigned calls;

static void fake_device_changed(struct device_state now, struct device_state was)
{
	got_now = now;
	got_was = was;
	calls++;
}

static uint32_t now;
static int tilt_setting;
static struct device_state ws = { .awake = true, .screen = DEVICE_SCREEN_ON };

struct device_state device_get_state(void)
{
	return ws;
}

uint32_t time_ms(void)
{
	return now;
}

uint32_t rtc_read(void)
{
	return 0;
}

int setting_get(enum setting s)
{
	return s == SETTING_TILT ? tilt_setting : 0;
}

static unsigned log_added, polls;
static bool poll_logging, poll_bare;

void hrlog_add(const uint32_t *t, const uint8_t *bpm, unsigned n)
{
	log_added += n;
}

uint32_t hrlog_get_last(void)
{
	return 0;
}

bool hrlog_poll(uint32_t now_ms, uint32_t rtc, unsigned interval_min, uint32_t steady_bpm,
		int contact, bool *no_contact)
{
	polls++;
	*no_contact = poll_bare;
	return poll_logging;
}

static bool tilt_takes, tilt_last;
static unsigned tilt_calls, accel_calls, heart_calls, passive_calls, grown;
static bool accel_last, heart_last, passive_last;
static unsigned passive_left;

static bool fake_tilt_set_enabled(bool enabled)
{
	tilt_calls++;
	tilt_last = enabled;
	return tilt_takes;
}

static void fake_accel_set_enabled(bool enabled)
{
	accel_calls++;
	accel_last = enabled;
}

static void fake_heart_rate_set_enabled(bool enabled)
{
	heart_calls++;
	heart_last = enabled;
}

static void fake_passive_set_enabled(bool enabled)
{
	passive_calls++;
	passive_last = enabled;
}

static unsigned fake_passive(uint32_t *t, uint8_t *bpm, unsigned max)
{
	if (!passive_left)
		return 0;
	passive_left--;
	t[0] = 1;
	bpm[0] = 60;
	return 1;
}

static uint32_t fake_heart_rate(uint8_t *status, unsigned *readings)
{
	*readings = 3;
	return 72;
}

static void fake_grew(void)
{
	grown++;
}

static const struct hub_driver sensor_hub = {
	.tilt_set_enabled = fake_tilt_set_enabled,
	.accel_set_enabled = fake_accel_set_enabled,
	.heart_rate_set_enabled = fake_heart_rate_set_enabled,
	.get_heart_rate = fake_heart_rate,
	.device_changed = fake_device_changed,
};

static void service(void)
{
	test_board.hub = &sensor_hub;
	now = 10000;
	CHECK(!sensors_want(SENSOR_TILT, SENSOR_USER_BACKGROUND, true) && tilt_calls == 1 &&
	      tilt_last);
	CHECK(!sensors_is_settled());
	now += SENSORS_RETRY_MS - 1;
	hub_poll();
	CHECK(tilt_calls == 1);
	now++;
	tilt_takes = true;
	hub_poll();
	CHECK(tilt_calls == 2 && tilt_last && sensors_is_settled());
	hub_poll();
	CHECK(tilt_calls == 2);
	sensors_want(SENSOR_TILT, SENSOR_USER_AP, true);
	CHECK(tilt_calls == 3);
	sensors_want(SENSOR_TILT, SENSOR_USER_BACKGROUND, false);
	CHECK(tilt_calls == 4 && tilt_last);
	sensors_want(SENSOR_TILT, SENSOR_USER_AP, false);
	CHECK(tilt_calls == 5 && !tilt_last);
	tilt_setting = TILT_WAKE;
	sensors_tilt_poll(now);
	CHECK(tilt_calls == 6 && !tilt_last);
	sensors_tilt_poll(now);
	CHECK(tilt_calls == 6);
	ws.awake = false;
	sensors_tilt_poll(now);
	CHECK(tilt_calls == 7 && tilt_last);
	ws.lent = true;
	sensors_tilt_poll(now);
	CHECK(tilt_calls == 8 && !tilt_last);

	sensors_want(SENSOR_ACCEL, SENSOR_USER_STILL, true);
	CHECK(accel_calls == 1 && accel_last);
	sensors_want(SENSOR_ACCEL, SENSOR_USER_APP, false);
	CHECK(accel_calls == 2 && accel_last);
	sensors_want(SENSOR_ACCEL, SENSOR_USER_STILL, false);
	CHECK(accel_calls == 3 && !accel_last);

	struct heart_pass p = { .present = true, .measure = true, .grew = fake_grew };
	sensors_heart(now, &p);
	CHECK(p.bpm == 72 && p.readings == 3 && polls == 1 && passive_calls == 0);
	sensors_heart_apply(&p);
	CHECK(heart_calls == 1 && heart_last);
	p = (struct heart_pass){ .present = true, .grew = fake_grew };
	poll_logging = true;
	sensors_heart(now, &p);
	sensors_heart_apply(&p);
	CHECK(p.logging && heart_calls == 2 && heart_last && !grown);
	poll_logging = false;
	poll_bare = true;
	sensors_heart(now, &p);
	CHECK(p.bare);
	sensors_heart_apply(&p);
	CHECK(!p.logging && heart_calls == 3 && !heart_last && grown == 1);
}

static void passive(void)
{
	static const struct hub_driver passive_hub = {
		.get_heart_rate = fake_heart_rate,
		.heart_rate_set_enabled = fake_heart_rate_set_enabled,
		.passive_set_enabled = fake_passive_set_enabled,
		.take_passive = fake_passive,
	};
	test_board.hub = &passive_hub;
	polls = grown = passive_calls = 0;
	passive_left = 2;
	struct heart_pass p = { .present = true, .interval_min = 10, .grew = fake_grew };
	sensors_heart(now, &p);
	CHECK(passive_calls == 1 && passive_last && log_added == 2 && grown == 2 && !polls);
	p.interval_min = 0;
	sensors_heart(now, &p);
	CHECK(passive_calls == 2 && !passive_last);
}

void floors_status(say_fn say)
{
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return -1;
}

static const struct hub_driver with_op = { .device_changed = fake_device_changed },
			       without_op = { 0 };

static unsigned sets;
static bool set_to[SENSOR_N];
static uint8_t gen;

static bool fake_set_sensor(enum sensor s, bool on)
{
	sets++;
	set_to[s] = on;
	return true;
}

static uint8_t fake_generation(void)
{
	return gen;
}

static void one_set(void)
{
	static const struct hub_driver set_hub = {
		.set_sensor = fake_set_sensor,
		.generation = fake_generation,
		.tilt_set_enabled = fake_tilt_set_enabled,
	};
	test_board.hub = &set_hub;
	tilt_calls = 0;
	CHECK(sensors_want(SENSOR_TILT, SENSOR_USER_BACKGROUND, true) && sets == 1 &&
	      set_to[SENSOR_TILT] && !tilt_calls);
	sensors_want(SENSOR_ACCEL, SENSOR_USER_STILL, true);
	CHECK(sets == 2 && set_to[SENSOR_ACCEL]);
	now += SENSORS_RETRY_MS;
	hub_poll();
	CHECK(sets == 2);
	gen++;
	unsigned before = sets;
	for (unsigned i = 0; i < SENSOR_N; i++)
		hub_poll();
	CHECK(sets == before + SENSOR_N && set_to[SENSOR_TILT] && set_to[SENSOR_ACCEL]);
	hub_poll();
	CHECK(sets == before + SENSOR_N);
}

static bool gps_takes, gps_last;
static unsigned gps_calls;

static bool fake_gps_set_enabled(bool enabled)
{
	gps_calls++;
	gps_last = enabled;
	return gps_takes;
}

static void gps(void)
{
	static const struct hub_driver gps_hub = { .gps_set_enabled = fake_gps_set_enabled };
	test_board.hub = &gps_hub;
	sensors_gps_poll(false);
	CHECK(!gps_calls);
	sensors_gps_poll(true);
	CHECK(gps_calls == 1 && gps_last && !sensors_is_settled());
	sensors_gps_poll(true);
	now += SENSORS_RETRY_MS - 1;
	hub_poll();
	CHECK(gps_calls == 1);
	now++;
	gps_takes = true;
	hub_poll();
	CHECK(gps_calls == 2 && gps_last && sensors_is_settled());
	sensors_gps_poll(true);
	now += SENSORS_RETRY_MS;
	hub_poll();
	CHECK(gps_calls == 2);

	gps_takes = false;
	sensors_gps_poll(false);
	CHECK(gps_calls == 3 && !gps_last && !sensors_is_settled());
	sensors_gps_poll(false);
	CHECK(gps_calls == 3);
	now += SENSORS_RETRY_MS;
	gps_takes = true;
	hub_poll();
	CHECK(gps_calls == 4 && !gps_last && sensors_is_settled());
}

static bool touch_waiting, touch_lent;

static bool fake_touch_init(void)
{
	return true;
}

static bool fake_touch_poll(struct touch *event)
{
	if (!touch_waiting)
		return false;
	touch_waiting = false;
	*event = (struct touch){ TOUCH_PALM, 1, 2, false, now };
	return true;
}

static void fake_touch_lend(bool to_ap)
{
	touch_lent = to_ap;
}

static void swipe(void)
{
	static const struct touch_driver driver = { .init = fake_touch_init,
						    .poll = fake_touch_poll,
						    .lend = fake_touch_lend };
	struct touch event;
	test_board.touch = &driver;
	CHECK(touch_init() && !touch_poll(&event) && touch_get_next_ms() == UINT32_MAX);

	touch_waiting = true;
	touch_inject(10, 20, 30, 40, 100);
	CHECK(touch_get_next_ms() == 1);
	CHECK(touch_poll(&event) && event.event == TOUCH_PALM);
	CHECK(touch_poll(&event) && event.event == TOUCH_DOWN && event.x == 10 && event.y == 20);
	CHECK(!touch_poll(&event));
	now += 100;
	CHECK(touch_poll(&event) && event.event == TOUCH_UP && event.x == 30 && event.y == 40);
	CHECK(!touch_poll(&event) && touch_get_next_ms() == UINT32_MAX);

	touch_inject(10, 20, 30, 40, 100);
	touch_lend(true);
	CHECK(touch_lent && !touch_poll(&event));
	touch_inject(10, 20, 30, 40, 100);
	CHECK(!touch_poll(&event) && touch_get_next_ms() == UINT32_MAX);
	touch_lend(false);
	touch_inject(10, 20, 30, 40, 100);
	CHECK(!touch_lent && touch_poll(&event) && event.event == TOUCH_DOWN);
}

int main(void)
{
	struct device_state on = { .awake = true, .screen = DEVICE_SCREEN_ON },
			    off = { .awake = false, .screen = DEVICE_SCREEN_ON };
	/* Passed on even as the initial state, for a hub that needs its screen. */
	test_board.hub = &with_op;
	hub_device_changed(on);
	CHECK(calls == 1 && got_now.awake && got_was.awake);
	test_board.hub = NULL;
	hub_device_changed(off);
	test_board.hub = &without_op;
	hub_device_changed(on);
	test_board.hub = &with_op;
	calls = 0;
	hub_device_changed(on);
	CHECK(calls == 0);
	hub_device_changed(off);
	CHECK(calls == 1 && !got_now.awake && got_was.awake);
	hub_device_changed(off);
	CHECK(calls == 1);
	struct device_state face = off;
	face.screen = DEVICE_SCREEN_AMBIENT;
	hub_device_changed(face);
	CHECK(calls == 2 && got_now.screen == DEVICE_SCREEN_AMBIENT && !got_was.awake &&
	      got_was.screen == DEVICE_SCREEN_ON);
	struct device_state lent = face;
	lent.lent = true;
	lent.wrist = 2;
	hub_device_changed(lent);
	CHECK(calls == 3 && got_now.lent && got_now.wrist == 2 && !got_was.lent);
	hub_device_changed(on);
	CHECK(calls == 4 && got_now.awake && got_was.lent);
	service();
	passive();
	one_set();
	gps();
	swipe();
	puts(failures ? "sensors_test: FAILED" : "sensors_test: ok");
	return failures != 0;
}
