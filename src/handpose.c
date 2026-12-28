#include "handpose.h"
#include "ui/ui.h"

/* The 9:15 line stock AsteroidOS uses, both hands on 12 and both on 6:
 * stacked hands cover one radius, where a round screen is narrow. */
enum {
	LINE,
	UP,
	DOWN
};
static const struct handpose poses[] = {
	[LINE] = { HANDS_POSE, 45, 135 },
	[UP] = { HANDS_POSE, 0, 0 },
	[DOWN] = { HANDS_POSE, 90, 90 },
};

/* By where each screen has a gap or the least to read: on 12 where a
 * button or the newest content is at the bottom or two columns meet in
 * the upper half, on 6 where the title is on top. */
static const uint8_t panel_pose[UI_PANELS] = {
	[UI_PANEL_LEFT] = DOWN,
	[UI_PANEL_RIGHT] = UP,
	[UI_PANEL_BOTTOM] = UP,
	[UI_PANEL_TOP] = UP,
};
/* clang-format off */
static const uint8_t app_pose[] = {
	[UI_APP_MUSIC] = DOWN,
	[UI_APP_SETTINGS] = DOWN,
	[UI_APP_ALARM] = UP,
	[UI_APP_WEATHER] = DOWN,
	[UI_APP_HEART_RATE] = UP,
	[UI_APP_FLASHLIGHT] = DOWN,
	[UI_APP_CALCULATOR] = DOWN,
	[UI_APP_DIAMONDS] = UP,
	[UI_APP_AGENDA] = UP,
	[UI_APP_ACTIVITY] = UP,
	[UI_APP_STEPS] = UP,
	[UI_APP_COMPASS] = DOWN,
};
/* clang-format on */

#define STEPS 180

/* 3 steps a second or a minute, and the hour hand a step every 20 s. */
static struct handpose sixty(uint32_t s)
{
	return (struct handpose){ HANDS_INSTRUMENT, (uint8_t)(s % 60 * 3),
				  (uint8_t)(s / 60 % 60 * 3 + s % 60 / 20) };
}

struct handpose handpose_calc_stopwatch(uint32_t elapsed_ms)
{
	return sixty(elapsed_ms / 1000);
}

/* Seconds left rounded up, as the timer's digits count them. */
struct handpose handpose_calc_timer(uint32_t left_ms, uint32_t set_ms)
{
	uint32_t s = left_ms / 1000 + (left_ms % 1000 != 0);
	struct handpose p = sixty(s);
	if (set_ms > 3600000)
		p.hour = left_ms < set_ms ? (uint8_t)((uint64_t)left_ms * STEPS / set_ms) :
					    STEPS - 1;
	return p;
}

struct handpose handpose_calc_wanted(const struct handpose_view *view, struct handpose cur)
{
	if (!view->awake)
		return (struct handpose){ .owner = HANDS_TIME };
	if (view->calibrate)
		return (struct handpose){ .owner = HANDS_CALIBRATE };
	/* A pop-up is gone in seconds: hands already aside stay put. */
	if (view->modal)
		return cur.owner == HANDS_POSE || cur.owner == HANDS_INSTRUMENT ? cur : poses[UP];
	if (view->panel == UI_PANEL_FACE)
		return (struct handpose){ .owner = HANDS_TIME };
	if (view->panel == UI_PANEL_APP && view->app == UI_APP_STOPWATCH)
		return handpose_calc_stopwatch(view->stopwatch_ms);
	if (view->panel == UI_PANEL_APP && view->app == UI_APP_TIMER)
		return handpose_calc_timer(view->timer_ms, view->timer_set_ms);
	if (view->panel == UI_PANEL_APP)
		return poses[view->app >= 0 && (unsigned)view->app < sizeof app_pose ?
				     app_pose[view->app] :
				     LINE];
	return poses[view->panel < UI_PANELS ? panel_pose[view->panel] : LINE];
}

static bool same(struct handpose a, struct handpose b)
{
	return a.owner == b.owner && a.minute == b.minute && a.hour == b.hour;
}

bool handpose_step(struct handpose_state *s, struct handpose want, uint32_t now)
{
	if (same(want, s->cur)) {
		s->waiting = false;
		return false;
	}
	if (!s->waiting) {
		s->waiting = true;
		s->since_t = now;
	}
	bool settle = want.owner == HANDS_POSE ||
		      (want.owner == HANDS_INSTRUMENT && s->cur.owner != HANDS_INSTRUMENT);
	if (settle && s->cur.owner != HANDS_CALIBRATE && now - s->since_t < HANDPOSE_SETTLE_MS)
		return false;
	s->cur = want;
	s->waiting = false;
	return true;
}

uint32_t handpose_get_next_ms(const struct handpose_state *state, uint32_t now)
{
	if (!state->waiting)
		return UINT32_MAX;
	uint32_t gone = now - state->since_t;
	return gone < HANDPOSE_SETTLE_MS ? HANDPOSE_SETTLE_MS - gone : 0;
}
