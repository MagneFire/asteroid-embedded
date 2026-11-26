/* Floors from the pressure and the steps on the host: stairs climbed
 * while walking, also a low floor, a flight within one reading, a flight
 * from rest and a brisk climb, not a lift, not the weather, not a slow
 * walk up a gentle slope, not a gust or a spike, not a noisy barometer;
 * several floors at once, a floor counted early lending the rest, and
 * the readings taken only while the steps move and once after. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "sensors/floors.h"
#include "sensors/hub.h"
#include "sensors/steps.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

/* 1013.25 hPa, and the change of it for a metre up there. */
#define SEA   (1013 * 4096 + 1024)
#define PER_M 492

static uint32_t fake_steps = HUB_NONE, added, starts;
static int32_t fake_p = SEA;
static bool done;

uint32_t hub_steps(void)
{
	return fake_steps;
}

bool hub_pressure_start(void)
{
	starts++;
	done = true;
	return true;
}

bool hub_pressure(int32_t *p)
{
	if (!done)
		return false;
	done = false;
	*p = fake_p;
	return true;
}

void steps_floors(uint32_t n)
{
	added += n;
}

/* A reading every 15 s for `n` readings, the height going up by cm and
 * the steps by `steps` each. */
static unsigned walk(struct floors *f, uint32_t *t, int32_t *cm, uint32_t *steps, unsigned n,
		     int32_t up, uint32_t per)
{
	unsigned floors = 0;
	for (unsigned i = 0; i < n; i++) {
		*t += FLOORS_MS;
		*cm += up;
		*steps += per;
		floors += floors_feed(f, *t, SEA - *cm * PER_M / 100, *steps);
	}
	return floors;
}

/* Readings every 15 s at the given heights and step counts. */
static unsigned seq(struct floors *f, uint32_t *t, const int32_t *cm, const uint32_t *steps,
		    unsigned n)
{
	unsigned floors = 0;
	for (unsigned i = 0; i < n; i++) {
		*t += FLOORS_MS;
		floors += floors_feed(f, *t, SEA - cm[i] * PER_M / 100, steps[i]);
	}
	return floors;
}

/* About ±60 cm a reading, the same every run. */
static int32_t noise(void)
{
	static uint32_t x = 1;
	int32_t sum = 0;
	for (unsigned i = 0; i < 4; i++) {
		x = x * 1103515245u + 12345u;
		sum += (int32_t)(x >> 16 & 0xff) - 128;
	}
	return sum * 60 / 148;
}

int main(void)
{
	struct floors f = { 0 };
	uint32_t t = 1000, steps = 0;
	int32_t cm = 0;

	/* Two floors of stairs, 6 m in 45 s with 20 steps a reading, after
	 * walking up to them. */
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 3, 200, 20) == 1);
	CHECK(walk(&f, &t, &cm, &steps, 1, 0, 20) == 1);

	/* Down again: nothing. */
	CHECK(walk(&f, &t, &cm, &steps, 3, -200, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);

	/* A low floor of 2.6 m within one reading. */
	CHECK(walk(&f, &t, &cm, &steps, 1, 260, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 2, 0, 20) == 1);

	/* Lifts of 3 m and 12 m with walking before and after: the steps
	 * during the ride are too few, and 6 m a reading is no stairs. */
	CHECK(walk(&f, &t, &cm, &steps, 4, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 300, 3) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 600, 4) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 600, 3) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 4, 0, 20) == 0);

	/* The weather while walking all afternoon: 1 hPa an hour. */
	memset(&f, 0, sizeof f);
	unsigned weather = 0;
	for (unsigned i = 0; i < 4 * 240; i++) {
		t += FLOORS_MS;
		steps += 20;
		weather += floors_feed(&f, t, SEA - (int32_t)(i * 4096 / 240), steps);
	}
	CHECK(weather == 0);

	/* A slope of 50 cm a minute for an hour: no stairs. */
	CHECK(walk(&f, &t, &cm, &steps, 240, 12, 20) == 0);

	/* A gust between readings: 15 m in one, back the next. */
	CHECK(walk(&f, &t, &cm, &steps, 1, 1500, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 3, -1500 / 3, 20) == 0);

	/* An hour of walking on one floor with a noisy barometer. */
	memset(&f, 0, sizeof f);
	unsigned noisy = 0;
	for (unsigned i = 0; i < 240; i++) {
		t += FLOORS_MS;
		steps += 25;
		noisy += floors_feed(&f, t, SEA - noise() * PER_M / 100, steps);
	}
	CHECK(noisy == 0);

	/* A pause on the stairs longer than the gap: the climb starts over. */
	memset(&f, 0, sizeof f);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 200, 20) == 0);
	t += 60000;
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 200, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 2, 0, 20) == 0);

	/* A shorter one is still the same climb. */
	memset(&f, 0, sizeof f);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 200, 20) == 0);
	t += 30000;
	CHECK(walk(&f, &t, &cm, &steps, 1, 200, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 0, 20) == 1);

	/* Five floors in a minute, counted on the way and the rest kept. */
	memset(&f, 0, sizeof f);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	unsigned five = walk(&f, &t, &cm, &steps, 4, 375, 25);
	CHECK(five + walk(&f, &t, &cm, &steps, 1, 0, 20) == 5);

	/* The steps going back, as after a reset, then a lift: not walked.
	 * A reading of no pressure is left out, and one far off starts over. */
	memset(&f, 0, sizeof f);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	steps = 0;
	CHECK(walk(&f, &t, &cm, &steps, 1, 300, 0) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 3, 300, 0) == 0);
	CHECK(floors_feed(&f, t + FLOORS_MS, 0, steps + 20) == 0);
	CHECK(floors_feed(&f, t + FLOORS_MS, 1, steps + 20) == 0);
	CHECK(floors_feed(&f, t + FLOORS_MS, 1000000000, steps + 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);

	/* A flight from rest, the first reading at its foot. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 300, 300 };
		static const uint32_t st[] = { 0, 14, 14 };
		CHECK(seq(&f, &t, cm, st, 3) == 1);
	}

	/* A flight at 25 cm a step over three readings. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 0, 75, 175, 300, 300 };
		static const uint32_t st[] = { 0, 20, 40, 44, 48, 52, 72 };
		CHECK(seq(&f, &t, cm, st, 7) == 1);
	}

	/* A lift after walking, the lowest reading well before it. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { -60, 30, 30, 30, 30, 300, 300, 300 };
		static const uint32_t st[] = { 60, 80, 100, 120, 140, 140, 160, 180 };
		CHECK(seq(&f, &t, cm, st, 8) == 0);
	}

	/* Floors of 2.6 m and 2.7 m one after the other. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 260, 260, 520, 520, 520 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80, 100, 120 };
		CHECK(seq(&f, &t, cm, st, 7) == 2);
	}
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 270, 270, 540, 540, 810, 810, 810 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80, 100, 120, 140, 160 };
		CHECK(seq(&f, &t, cm, st, 9) == 3);
	}

	/* Down and up again after a floor: not the same climb. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 300, 300, 300, 0, 0, 0, 300, 300, 300 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80, 100, 120, 140, 160, 180, 200 };
		CHECK(seq(&f, &t, cm, st, 11) == 2);
	}

	/* Five floors at 40 cm a second. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 600, 1200, 1500, 1500, 1500 };
		static const uint32_t st[] = { 0, 20, 45, 70, 85, 105, 125 };
		CHECK(seq(&f, &t, cm, st, 7) == 5);
	}

	/* 2.5 m counts, and lends its last 50 cm: 1.9 m more is not the next. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 250, 250, 250, 440, 440, 440 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80, 100, 120, 140 };
		CHECK(seq(&f, &t, cm, st, 8) == 1);
	}

	/* Nothing lent after a lift, a pause past the gap, or the window. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 300, 300, 300, 500, 500, 500 };
		static const uint32_t st[] = { 0, 20, 20, 20, 40, 60, 80, 100 };
		CHECK(seq(&f, &t, cm, st, 8) == 0);
	}
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 300, 300, 300 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80 };
		static const int32_t cm2[] = { 300, 300, 300, 500, 500, 500 };
		static const uint32_t st2[] = { 100, 120, 140, 160, 180, 200 };
		CHECK(seq(&f, &t, cm, st, 5) == 1);
		t += 70000;
		CHECK(seq(&f, &t, cm2, st2, 6) == 0);
	}
	memset(&f, 0, sizeof f);
	{
		static const int32_t h1[] = { 0, 0, 300, 300, 300 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80 };
		static const int32_t h2[] = { 300, 300, 300, 300, 300, 300, 300, 300,
					      300, 300, 300, 300, 500, 500, 500 };
		static const uint32_t st2[] = { 100, 120, 140, 160, 180, 200, 220, 240,
						260, 280, 300, 320, 340, 360, 380 };
		CHECK(seq(&f, &t, h1, st, 5) == 1);
		CHECK(seq(&f, &t, h2, st2, 15) == 0);
	}

	/* 2.7 m over 2.5 minutes counts, over 4 minutes not. */
	memset(&f, 0, sizeof f);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 10, 27, 20) + walk(&f, &t, &cm, &steps, 1, 0, 20) == 1);
	memset(&f, 0, sizeof f);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 20) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 16, 17, 20) == 0);

	/* A flight with 6 steps is no flight. */
	memset(&f, 0, sizeof f);
	CHECK(walk(&f, &t, &cm, &steps, 3, 0, 6) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 300, 6) + walk(&f, &t, &cm, &steps, 2, 0, 6) == 0);

	/* A climb at 45 cm a second, faster than the median keeps up with. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 675, 675, 675 };
		static const uint32_t st[] = { 0, 20, 60, 80, 100 };
		CHECK(seq(&f, &t, cm, st, 5) == 2);
	}

	/* A spike of one reading, and a 12 m lift in one, both with steps. */
	memset(&f, 0, sizeof f);
	{
		static const int32_t cm[] = { 0, 0, 400, 0, 0, 1200, 1200, 1200, 1200 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80, 200, 220, 240, 260 };
		CHECK(seq(&f, &t, cm, st, 9) == 0);
	}

	/* The poll: no reading while the steps stand still, one per pass
	 * while they move and one after, taken in on the next pass. */
	fake_steps = 100;
	CHECK(!floors_poll(0) && starts == 0);
	CHECK(!floors_poll(FLOORS_MS) && starts == 0);
	uint32_t now = FLOORS_MS;
	int32_t h = 0;
	for (unsigned i = 0; i < 5; i++) {
		now += FLOORS_MS;
		fake_steps += 20;
		h += 200;
		fake_p = SEA - h * PER_M / 100;
		floors_poll(now);
	}
	CHECK(starts == 5);
	now += FLOORS_MS;
	floors_poll(now);
	CHECK(starts == 6 && added == 2);
	now += FLOORS_MS;
	floors_poll(now);
	CHECK(starts == 6 && added == 2);

	printf(failures ? "floors_test: %d failures\n" : "floors_test: ok\n", failures);
	return failures != 0;
}
