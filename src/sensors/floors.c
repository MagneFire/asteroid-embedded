/* A floor is a rise of 3 m within WINDOW_MS, counted from 2.4 m and the
 * next from 1.8 m above that one's top, so 2.6 m floors in a house count
 * too. It needs a step for each CM_PER_STEP from the foot of the rise,
 * taken as late as it can be, so the walk up to a lift is not counted
 * for the ride. The weather moves the pressure without steps. A reading
 * faster than JUMP_CM_S from the one before is a lift or a gust, and one
 * after more than GAP_MS starts over. Heights are the median of three
 * readings, as one is ±1 m on sturgeon's barometer; elsewhere the first
 * after a start fills the median, so a flight from rest counts. The
 * height comes from the change of pressure, 8434 m times its fraction
 * at 15 °C, so the barometer's offset does not matter. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "sensors/floors.h"
#include "sensors/hub.h"
#include "sensors/steps.h"

#define FLOOR_CM   300
#define TRIGGER_CM 240
#define CARRY_CM   (FLOOR_CM - TRIGGER_CM)
#define WINDOW_MS  180000
#define GAP_MS     60000
/* Faster than stairs are climbed. */
#define JUMP_CM_S          70
#define FOOT_CM            80
#define CM_PER_STEP        30
#define COARSE_CM_PER_STEP 60
#define SCALE_HEIGHT_CM    843400

static int32_t median3(const int32_t *v)
{
	int32_t lo = v[0] < v[1] ? v[0] : v[1], hi = v[0] < v[1] ? v[1] : v[0];
	return v[2] < lo ? lo : v[2] > hi ? hi : v[2];
}

unsigned floors_feed(struct floors *f, uint32_t t, int32_t pressure, uint32_t steps)
{
	if (pressure <= 0)
		return 0;
	int64_t up = f->have ? -(int64_t)SCALE_HEIGHT_CM * (pressure - f->pressure) / pressure : 0;
	uint32_t dt = t - f->time_ms;
	bool ok = f->have && dt <= GAP_MS && (int32_t)(steps - f->steps) >= 0 &&
		  (up < 0 ? -up : up) * 1000 <= (int64_t)JUMP_CM_S * dt;
	/* The median lags a reading behind, and so do the steps it goes with. */
	uint32_t before = f->have ? f->steps : steps;
	f->have = true;
	f->time_ms = t;
	f->steps = steps;
	f->pressure = pressure;
	if (ok) {
		f->height_cm += (int32_t)up;
	} else {
		f->raw_n = f->n_window = 0;
		f->counted = false;
		if (!f->coarse) {
			f->raw[0] = f->raw[1] = f->height_cm;
			f->raw_n = 2;
		}
	}
	if (f->raw_n == 3)
		memmove(&f->raw[0], &f->raw[1], sizeof f->raw[0] * --f->raw_n);
	f->raw[f->raw_n++] = f->height_cm;
	if (f->raw_n < 3)
		return 0;
	int32_t h = median3(f->raw), low = h;
	unsigned keep = 0;
	for (unsigned i = 0; i < f->n_window; i++)
		if (t - f->window[i].time_ms <= WINDOW_MS) {
			f->window[keep++] = f->window[i];
			if (f->window[i].height_cm < low)
				low = f->window[i].height_cm;
		} else if (i == 0) {
			f->counted = false;
		}
	f->n_window = keep;
	if (f->counted && h < f->window[0].height_cm - CARRY_CM - FOOT_CM)
		f->counted = false;
	if (f->counted && low < f->window[0].height_cm)
		low = f->window[0].height_cm;
	int32_t trigger = f->counted ? TRIGGER_CM - CARRY_CM : TRIGGER_CM;
	if (h - low >= trigger) {
		unsigned foot = 0;
		for (unsigned i = 0; i < f->n_window; i++)
			if (f->window[i].height_cm <= h - trigger + FOOT_CM)
				foot = i;
		uint32_t per = f->coarse ? COARSE_CM_PER_STEP : CM_PER_STEP;
		bool walked = (int64_t)(before - f->window[foot].steps) * per >=
			      h - f->window[foot].height_cm;
		unsigned n = (unsigned)((h - low + FLOOR_CM - trigger) / FLOOR_CM);
		f->window[0].time_ms = t;
		f->window[0].height_cm = walked ? low + (int32_t)n * FLOOR_CM : h;
		f->window[0].steps = before;
		f->n_window = 1;
		f->counted = walked;
		return walked ? n : 0;
	}
	if (f->n_window == FLOORS_WINDOW) {
		memmove(&f->window[0], &f->window[1], sizeof f->window[0] * --f->n_window);
		f->counted = false;
	}
	f->window[f->n_window].time_ms = t;
	f->window[f->n_window].height_cm = h;
	f->window[f->n_window++].steps = before;
	return 0;
}

static struct floors floors;
static bool asked, trailing;
static uint32_t asked_t, asked_steps, last_steps = HUB_NONE;
static uint32_t readings, counted;

static unsigned take(uint32_t t, int32_t pressure, uint32_t steps)
{
	readings++;
	floors.coarse = hub_has_climbs();
	unsigned n = floors_feed(&floors, t, pressure, steps);
	if (n) {
		counted += n;
		steps_floors(n);
	}
	return n;
}

bool floors_poll(uint32_t now)
{
	int32_t p;
	unsigned n = 0;
	struct hub_climb c[8];
	for (unsigned k; (k = hub_take_climbs(c, ARRAY_SIZE(c)));)
		for (unsigned i = 0; i < k; i++)
			n += take(c[i].time_ms, c[i].pressure, c[i].steps);
	if (asked && hub_take_pressure(&p)) {
		asked = false;
		n += take(asked_t, p, asked_steps);
	}
	uint32_t steps = hub_get_steps();
	if (steps == HUB_NONE)
		return n != 0;
	/* One more on the first pass after the steps stop: the median needs
	 * it for a flight just walked. A walk counts before its steps do, so
	 * that the foot of the stairs has a reading. */
	bool moved = (steps != last_steps && last_steps != HUB_NONE) || hub_is_walking();
	if ((moved || trailing) && hub_pressure_start()) {
		asked = true;
		asked_t = now;
		asked_steps = steps;
	}
	trailing = moved;
	last_steps = steps;
	return n != 0;
}

void floors_status(say_fn say)
{
	say("floors: %lu readings, %lu floors, %ld cm since the first, %u in the window\n",
	    readings, counted, (long)floors.height_cm, floors.n_window);
}
