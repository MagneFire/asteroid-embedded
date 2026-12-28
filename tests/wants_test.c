#include <stdio.h>
#include "sensors/wants.h"
#include "check.h"

static void tilt_wanted(void)
{
	struct device_state awake = { .awake = true, .screen = DEVICE_SCREEN_ON },
			    asleep = { .screen = DEVICE_SCREEN_OFF }, lent = asleep;
	lent.lent = true;
	CHECK(!sensors_is_tilt_wanted(awake, false));
	CHECK(sensors_is_tilt_wanted(awake, true));
	CHECK(sensors_is_tilt_wanted(asleep, false));
	CHECK(sensors_is_tilt_wanted(asleep, true));
	CHECK(!sensors_is_tilt_wanted(lent, false));
	CHECK(!sensors_is_tilt_wanted(lent, true));
}

int main(void)
{
	tilt_wanted();
	struct wants w = WANTS_INIT;
	enum sensor s;
	bool on;
	CHECK(wants_is_settled(&w) && !wants_next(&w, 5000, &s, &on));

	wants_set(&w, SENSOR_ACCEL, SENSOR_USER_APP, true);
	wants_set(&w, SENSOR_ACCEL, SENSOR_USER_STILL, true);
	CHECK(wants_is_on(&w, SENSOR_ACCEL) && wants_has_user(&w, SENSOR_ACCEL, SENSOR_USER_STILL));
	wants_set(&w, SENSOR_ACCEL, SENSOR_USER_APP, false);
	CHECK(wants_is_on(&w, SENSOR_ACCEL) && !wants_has_user(&w, SENSOR_ACCEL, SENSOR_USER_APP));
	CHECK(!wants_is_settled(&w));
	CHECK(wants_next(&w, 5000, &s, &on) && s == SENSOR_ACCEL && on);
	wants_done(&w, SENSOR_ACCEL, true, 5000);
	CHECK(wants_is_settled(&w) && !wants_next(&w, 9000, &s, &on));
	wants_set(&w, SENSOR_ACCEL, SENSOR_USER_STILL, false);
	CHECK(!wants_is_on(&w, SENSOR_ACCEL));

	wants_set(&w, SENSOR_TILT, SENSOR_USER_BACKGROUND, true);
	wants_failed(&w, SENSOR_TILT, 10000);
	wants_failed(&w, SENSOR_ACCEL, 10000);
	CHECK(!wants_next(&w, 10000 + SENSORS_RETRY_MS - 1, &s, &on));
	CHECK(wants_next(&w, 10000 + SENSORS_RETRY_MS, &s, &on) && s == SENSOR_TILT && on);
	wants_done(&w, SENSOR_TILT, true, 11000);
	CHECK(wants_next(&w, 11000, &s, &on) && s == SENSOR_ACCEL && !on);
	wants_done(&w, SENSOR_ACCEL, false, 11000);
	CHECK(wants_is_settled(&w));
	/* Across the wrap of the clock. */
	wants_failed(&w, SENSOR_TILT, UINT32_MAX - 100);
	CHECK(!wants_next(&w, 500, &s, &on));
	CHECK(wants_next(&w, 900, &s, &on) && s == SENSOR_TILT);
	wants_done(&w, SENSOR_TILT, true, 900);

	wants_lost(&w, 1);
	CHECK(w.generation == 1 && !wants_is_settled(&w));
	CHECK(wants_next(&w, 5000, &s, &on) && s == SENSOR_TILT && on);
	wants_done(&w, s, on, 5000);
	CHECK(wants_next(&w, 5000, &s, &on) && s == SENSOR_ACCEL && !on);
	wants_done(&w, s, on, 5000);
	CHECK(wants_next(&w, 5000, &s, &on) && s == SENSOR_HEART && !on);
	puts(failures ? "wants_test: FAILED" : "wants_test: ok");
	return failures != 0;
}
