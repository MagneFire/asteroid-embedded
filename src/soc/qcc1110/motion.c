#include <string.h>
#include "asteroid.h"
#include "sensors/ak09918.h"
#include "sensors/pedometer.h"
#include "sensors/raise.h"
#include "bg.h"
#include "bmi26x.h"

#define MAG_ADDR        0x0c
#define MAG_COMPANY     0x48
#define ACCEL_MS_MIN    80
#define STEPS_AWAKE_MS  1000
#define STEPS_ASLEEP_MS 60000
#define MG_TO_MS2       0.00980665f
#define GAP_MS          200

static struct pedometer pedometer;
static struct raise raise;
static struct bmi26x_sample sample;
static bool has_compass, has_sample, was_running, was_walking, odd;
static uint32_t sample_t, accel_t, steps_t, mag_t;
static uint32_t sent_steps, tilts, sent_tilts;

static bool is_counting(void)
{
	return wants.enabled[BG_SENSOR_STEPS];
}

static bool is_tilt_enabled(void)
{
	return wants.enabled[BG_SENSOR_TILT] && wants.asleep;
}

static bool is_compass_on(void)
{
	return wants.enabled[BG_SENSOR_MAG] && has_compass;
}

void motion_init(void)
{
	uint8_t company = 0;
	has_compass = !i2c_reg_read(0, MAG_ADDR, 0, &company, 1) && company == MAG_COMPANY;
	int ret = bmi26x_init();
	log_printf("motion: id %02x (%d), %s\n", bmi26x_get_id(), ret,
		   bmi26x_is_ready() ? "ready" : "no configuration yet");
	pedometer_init(&pedometer);
	raise_init(&raise);
}

bool motion_has_compass(void)
{
	return has_compass;
}

void motion_update(void)
{
	enum bmi26x_mode mode = is_compass_on() ? BMI26X_MOTION :
				is_counting() || is_tilt_enabled() ||
						wants.enabled[BG_SENSOR_ACCEL] ?
						  BMI26X_ACCEL :
						  BMI26X_OFF;
	bool running = mode != BMI26X_OFF && bmi26x_is_ready();
	if (bmi26x_is_ready()) {
		int ret = bmi26x_set_mode(mode);
		if (ret)
			log_printf("motion: mode %u failed (%d)\n", mode, ret);
	}
	if (running && !was_running) {
		pedometer_gap(&pedometer, time_ms() - sample_t);
		raise_init(&raise);
		sample_t = time_ms();
	}
	was_running = running;
	has_sample = has_sample && running;
	raise_screen(&raise, !wants.asleep);
	ak09918_set_period(is_compass_on() ? wants.period_ms[BG_SENSOR_MAG] : 0);
}

static void scale_accel(int16_t accel_mg[3])
{
	for (int i = 0; i < 3; i++)
		accel_mg[i] = (int16_t)(sample.accel[i] * 1000 / BMI26X_ACCEL_PER_G);
}

/* At 25 Hz, in either mode. */
static void feed(uint32_t now)
{
	int16_t accel_mg[3];
	float accel[3];
	uint32_t elapsed_ms = now - sample_t;
	sample_t = now;
	scale_accel(accel_mg);
	if (is_counting()) {
		if (elapsed_ms > GAP_MS)
			pedometer_gap(&pedometer, elapsed_ms);
		pedometer_feed(&pedometer, accel_mg);
	}
	if (!wants.enabled[BG_SENSOR_TILT])
		return;
	for (int i = 0; i < 3; i++)
		accel[i] = (float)accel_mg[i] * MG_TO_MS2;
	if (raise_feed(&raise, accel, !wants.asleep) == RAISE_UP && wants.asleep)
		tilts++;
}

static void send_accel(uint32_t now)
{
	uint32_t period_ms = wants.period_ms[BG_SENSOR_ACCEL];
	if (period_ms < ACCEL_MS_MIN)
		period_ms = ACCEL_MS_MIN;
	if (!wants.enabled[BG_SENSOR_ACCEL] || !has_sample || now - accel_t < period_ms)
		return;
	struct bg_accel event = { 0 };
	scale_accel(event.accel_mg);
	if (!bg_send_event(BG_ACCEL, &event, sizeof event))
		accel_t = now;
}

static void send_steps(uint32_t now)
{
	uint32_t period_ms = wants.asleep ? STEPS_ASLEEP_MS : STEPS_AWAKE_MS;
	if ((pedometer.steps == sent_steps && pedometer.counting == was_walking) ||
	    now - steps_t < period_ms)
		return;
	struct bg_steps event = { .steps = pedometer.steps, .walking = pedometer.counting };
	if (bg_send_event(BG_STEPS, &event, sizeof event))
		return;
	steps_t = now;
	sent_steps = event.steps;
	was_walking = event.walking;
}

static void send_tilt(void)
{
	struct bg_wrist_tilt event = { tilts };
	if (tilts != sent_tilts && !bg_send_event(BG_WRIST_TILT, &event, sizeof event))
		sent_tilts = event.count;
}

static void poll_compass(uint32_t now)
{
	if (!is_compass_on() || now - mag_t < wants.period_ms[BG_SENSOR_MAG])
		return;
	mag_t = now;
	int16_t field[3];
	int ret = ak09918_read(field);
	if (ret == AK09918_NONE)
		return;
	struct bg_mag event = { .overflow = ret == AK09918_OVERFLOW, .has_motion = has_sample };
	if (ret == AK09918_OK) {
		event.field[0] = field[1];
		event.field[1] = (int16_t)(field[0] == INT16_MIN ? INT16_MAX : -field[0]);
		event.field[2] = field[2];
	}
	if (has_sample) {
		scale_accel(event.accel_mg);
		memcpy(event.gyro, sample.gyro, sizeof event.gyro);
	}
	/* A newer one replaces it. */
	(void)!bg_send_event(BG_MAG, &event, sizeof event);
}

void motion_poll(uint32_t now)
{
	if (bmi26x_take_sample(&sample)) {
		has_sample = true;
		odd = !odd;
		if (!is_compass_on() || odd)
			feed(now);
	}
	send_accel(now);
	send_steps(now);
	send_tilt();
	poll_compass(now);
}
