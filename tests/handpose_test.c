/* Who has the hands, and where they go for what is on show. */
#include <stdio.h>
#include "handpose.h"
#include "ui/ui.h"
#include "check.h"

static struct handpose_state s;
static struct handpose_view v;

static bool step(uint32_t now)
{
	return handpose_step(&s, handpose_calc_wanted(&v, s.cur), now);
}

static bool at(unsigned owner, unsigned minute, unsigned hour)
{
	return s.cur.owner == owner && s.cur.minute == minute && s.cur.hour == hour;
}

/* Each screen's pose, and the 9:15 line for an app the table lacks. */
static void poses(void)
{
	const struct handpose none = { .owner = HANDS_TIME };
	struct handpose p;
	v = (struct handpose_view){ .awake = true, .panel = UI_PANEL_FACE };
	CHECK(handpose_calc_wanted(&v, none).owner == HANDS_TIME);
	v.panel = UI_PANEL_LEFT;
	p = handpose_calc_wanted(&v, none);
	CHECK(p.owner == HANDS_POSE && p.minute == 90 && p.hour == 90);
	v.panel = UI_PANEL_TOP;
	p = handpose_calc_wanted(&v, none);
	CHECK(p.owner == HANDS_POSE && p.minute == 0 && p.hour == 0);
	v.panel = UI_PANEL_APP;
	v.app = UI_APP_AGENDA;
	p = handpose_calc_wanted(&v, none);
	CHECK(p.minute == 0 && p.hour == 0);
	v.app = UI_APP_SETTINGS;
	p = handpose_calc_wanted(&v, none);
	CHECK(p.minute == 90 && p.hour == 90);
	v.app = 99;
	p = handpose_calc_wanted(&v, none);
	CHECK(p.owner == HANDS_POSE && p.minute == 45 && p.hour == 135);
	v.app = -1;
	p = handpose_calc_wanted(&v, none);
	CHECK(p.minute == 45 && p.hour == 135);
	v.awake = false;
	CHECK(handpose_calc_wanted(&v, none).owner == HANDS_TIME);
}

/* A swipe past a screen leaves the hands on the time; staying moves them
 * once, to the pose wanted when the wait is over. */
static void settles(void)
{
	s = (struct handpose_state){ 0 };
	v = (struct handpose_view){ .awake = true, .panel = UI_PANEL_BOTTOM };
	CHECK(!step(1000) && handpose_get_next_ms(&s, 1000) == HANDPOSE_SETTLE_MS);
	v.panel = UI_PANEL_FACE;
	CHECK(!step(1300) && handpose_get_next_ms(&s, 1300) == UINT32_MAX);
	v.panel = UI_PANEL_BOTTOM;
	CHECK(!step(2000));
	v.panel = UI_PANEL_APP;
	v.app = UI_APP_SETTINGS;
	CHECK(!step(2300) && handpose_get_next_ms(&s, 2300) == 200);
	CHECK(step(2500) && at(HANDS_POSE, 90, 90));
	CHECK(!step(2600) && handpose_get_next_ms(&s, 2600) == UINT32_MAX);
}

/* From one pose to another the hands go straight there after the same
 * wait, and back to the time at once. */
static void pose_to_pose(void)
{
	s = (struct handpose_state){ .cur = { HANDS_POSE, 90, 90 } };
	v = (struct handpose_view){ .awake = true, .panel = UI_PANEL_APP, .app = UI_APP_AGENDA };
	CHECK(!step(1000));
	CHECK(at(HANDS_POSE, 90, 90));
	CHECK(step(1500) && at(HANDS_POSE, 0, 0));
	v.panel = UI_PANEL_FACE;
	CHECK(step(1600) && at(HANDS_TIME, 0, 0));
	v.panel = UI_PANEL_APP;
	CHECK(!step(1700));
	v.awake = false;
	CHECK(!step(1800) && at(HANDS_TIME, 0, 0) && handpose_get_next_ms(&s, 1800) == UINT32_MAX);
}

/* A pop-up moves hands on the time aside, and leaves a pose alone. */
static void popup(void)
{
	s = (struct handpose_state){ 0 };
	v = (struct handpose_view){ .awake = true, .modal = true, .panel = UI_PANEL_FACE };
	CHECK(!step(0) && step(500) && at(HANDS_POSE, 0, 0));
	v.modal = false;
	CHECK(step(600) && at(HANDS_TIME, 0, 0));
	s.cur = (struct handpose){ HANDS_POSE, 90, 90 };
	v = (struct handpose_view){
		.awake = true, .modal = true, .panel = UI_PANEL_APP, .app = UI_APP_SETTINGS
	};
	CHECK(!step(1000) && !step(2000) && at(HANDS_POSE, 90, 90));
}

/* Calibration takes the hands at once, to 12, and gives them back at
 * once to the pose or the time; asleep it does not hold them. */
static void calibration(void)
{
	s = (struct handpose_state){ .cur = { HANDS_POSE, 90, 90 } };
	v = (struct handpose_view){
		.awake = true, .calibrate = true, .panel = UI_PANEL_APP, .app = UI_APP_SETTINGS
	};
	CHECK(step(1000) && at(HANDS_CALIBRATE, 0, 0));
	CHECK(!step(1100));
	v.calibrate = false;
	CHECK(step(1200) && at(HANDS_POSE, 90, 90));
	v.calibrate = true;
	CHECK(step(1300) && at(HANDS_CALIBRATE, 0, 0));
	v.awake = false;
	CHECK(step(1400) && at(HANDS_TIME, 0, 0));
	v.awake = true;
	CHECK(step(1500) && at(HANDS_CALIBRATE, 0, 0));
	v.calibrate = false;
	v.panel = UI_PANEL_FACE;
	CHECK(step(1600) && at(HANDS_TIME, 0, 0));
}

static bool is(struct handpose p, unsigned minute, unsigned hour)
{
	return p.owner == HANDS_INSTRUMENT && p.minute == minute && p.hour == hour;
}

static void readings(void)
{
	CHECK(is(handpose_calc_stopwatch(0), 0, 0));
	CHECK(is(handpose_calc_stopwatch(999), 0, 0));
	CHECK(is(handpose_calc_stopwatch(1000), 3, 0));
	CHECK(is(handpose_calc_stopwatch(59999), 177, 2));
	CHECK(is(handpose_calc_stopwatch(60000), 0, 3));
	CHECK(is(handpose_calc_stopwatch(15 * 60000 + 40000), 120, 47));
	CHECK(is(handpose_calc_stopwatch(3600000), 0, 0));
	CHECK(is(handpose_calc_stopwatch(3661000), 3, 3));
	CHECK(is(handpose_calc_timer(300000, 300000), 0, 15));
	CHECK(is(handpose_calc_timer(299001, 300000), 0, 15));
	CHECK(is(handpose_calc_timer(299000, 300000), 177, 14));
	CHECK(is(handpose_calc_timer(0, 300000), 0, 0));
	CHECK(is(handpose_calc_timer(3600000, 3600000), 0, 0));
	CHECK(is(handpose_calc_timer(3600001, 3600001), 3, 179));
	CHECK(is(handpose_calc_timer(5400000, 5400000), 0, 179));
	CHECK(is(handpose_calc_timer(5399000, 5400000), 177, 179));
	CHECK(is(handpose_calc_timer(3000000, 6000000), 0, 90));
	CHECK(is(handpose_calc_timer(1500000, 6000000), 0, 45));
}

static void stopwatch(void)
{
	s = (struct handpose_state){ 0 };
	v = (struct handpose_view){
		.awake = true, .panel = UI_PANEL_APP, .app = UI_APP_STOPWATCH, .stopwatch_ms = 5000
	};
	CHECK(!step(1000) && handpose_get_next_ms(&s, 1000) == HANDPOSE_SETTLE_MS);
	v.stopwatch_ms = 5400;
	CHECK(!step(1400));
	CHECK(step(1500) && at(HANDS_INSTRUMENT, 15, 0));
	v.stopwatch_ms = 5900;
	CHECK(!step(2000));
	v.stopwatch_ms = 6000;
	CHECK(step(2100) && at(HANDS_INSTRUMENT, 18, 0));
	v.modal = true;
	v.stopwatch_ms = 9000;
	CHECK(!step(5100) && at(HANDS_INSTRUMENT, 18, 0));
	v.modal = false;
	CHECK(step(5200) && at(HANDS_INSTRUMENT, 27, 0));
	v.stopwatch_ms = 0;
	CHECK(step(5300) && at(HANDS_INSTRUMENT, 0, 0));
	v.stopwatch_ms = 10000;
	CHECK(step(5400));
	v.awake = false;
	CHECK(step(5500) && at(HANDS_TIME, 0, 0));
	v.awake = true;
	CHECK(!step(6000) && step(6500) && at(HANDS_INSTRUMENT, 30, 0));
	v.panel = UI_PANEL_FACE;
	CHECK(step(6600) && at(HANDS_TIME, 0, 0));
}

static void timer(void)
{
	s = (struct handpose_state){ .cur = { HANDS_POSE, 90, 90 } };
	v = (struct handpose_view){ .awake = true,
				    .panel = UI_PANEL_APP,
				    .app = UI_APP_TIMER,
				    .timer_ms = 120000,
				    .timer_set_ms = 120000 };
	CHECK(!step(0) && step(500) && at(HANDS_INSTRUMENT, 0, 6));
	v.timer_ms = 119500;
	CHECK(!step(600));
	v.timer_ms = 119000;
	CHECK(step(1100) && at(HANDS_INSTRUMENT, 177, 5));
	v.app = UI_APP_SETTINGS;
	CHECK(!step(1200) && step(1700) && at(HANDS_POSE, 90, 90));
	v.app = UI_APP_TIMER;
	CHECK(!step(1800) && step(2300) && at(HANDS_INSTRUMENT, 177, 5));
	v.calibrate = true;
	CHECK(step(2400) && at(HANDS_CALIBRATE, 0, 0));
	v.calibrate = false;
	CHECK(step(2500) && at(HANDS_INSTRUMENT, 177, 5));
}

int main(void)
{
	poses();
	settles();
	pose_to_pose();
	popup();
	calibration();
	readings();
	stopwatch();
	timer();
	if (failures)
		return 1;
	printf("handpose_test: ok\n");
	return 0;
}
