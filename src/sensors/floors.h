/* Floors climbed, from the barometer and the steps: a rise of a floor's
 * height within a few minutes of walking. */
#ifndef FLOORS_H
#define FLOORS_H
#include <stdbool.h>
#include <stdint.h>

/* How often a reading is taken while the steps go up, on passes the
 * watch makes anyway. */
#define FLOORS_MS 15000
/* A hub that keeps the readings itself is asked this often, asleep
 * too, before its own store runs over. */
#define FLOORS_KEEP_MS 600000
#define FLOORS_WINDOW  16

/* coarse: steps a minute at a time and a noisy barometer, as a hub that
 * keeps the readings gives; counted: the window's first height is the
 * top of the floors counted. */
struct floors {
	bool have, counted, coarse;
	uint32_t time_ms, steps;
	int32_t pressure, height_cm, raw[3];
	unsigned raw_n, n_window;

	struct {
		uint32_t time_ms, steps;
		int32_t height_cm;
	} window[FLOORS_WINDOW];
};

/* A reading in any pressure unit taken at time_ms with the step count
 * then: the floors it completes. */
unsigned floors_feed(struct floors *floors, uint32_t time_ms, int32_t pressure, uint32_t steps);
/* Takes the last reading in and asks for the next one; the floors go
 * to the day's steps. True when there were any. */
bool floors_poll(uint32_t now);
void floors_status(say_fn say);
#endif
