/* Floors from the pressure and the steps on the host: stairs climbed
 * while walking, also a low floor, a flight within one reading, a flight
 * from rest and a brisk climb, not a lift, not the weather, not a slow
 * walk up a gentle slope, not a gust or a spike, not a noisy barometer;
 * several floors at once, a floor counted early lending the rest, a
 * climb sturgeon's barometer saw on the wrist, and the readings taken
 * only while the steps move and once after. */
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
static bool climbs_hub, walking;
static int32_t fake_p = SEA;
static bool done;

bool hub_has_climbs(void)
{
	return climbs_hub;
}

uint32_t hub_steps(void)
{
	return fake_steps;
}

bool hub_walking(void)
{
	return walking;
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

/* The readings a hub took on its own while the watch slept. */
static struct hub_climb kept[20];
static unsigned kept_n, kept_at;

unsigned hub_climbs(struct hub_climb *c, unsigned max)
{
	unsigned k = kept_n - kept_at < max ? kept_n - kept_at : max;
	memcpy(c, kept + kept_at, k * sizeof *c);
	kept_at += k;
	return k;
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

/* Sturgeon on the wrist, 2026-12-06: still, then 104 steps by the
 * minute and a climb of about 3.1 m inside one reading; seconds, raw
 * pressure and steps. */
static const struct {
	uint32_t s;
	int32_t p;
	uint32_t steps;
} worn[] = {
	{ 0, 2128892, 58 },    { 42, 2128852, 58 },   { 57, 2128872, 58 },   { 72, 2128840, 58 },
	{ 87, 2129348, 58 },   { 102, 2129092, 58 },  { 117, 2128584, 58 },  { 132, 2128852, 58 },
	{ 147, 2128684, 58 },  { 162, 2128880, 58 },  { 177, 2128828, 58 },  { 192, 2128628, 58 },
	{ 207, 2128740, 58 },  { 222, 2128752, 58 },  { 237, 2128680, 58 },  { 252, 2128840, 58 },
	{ 267, 2128612, 58 },  { 282, 2128828, 58 },  { 297, 2128800, 58 },  { 312, 2128712, 58 },
	{ 327, 2128604, 58 },  { 342, 2128756, 58 },  { 357, 2128852, 58 },  { 372, 2129064, 58 },
	{ 387, 2128876, 58 },  { 402, 2128880, 58 },  { 417, 2128832, 58 },  { 432, 2129132, 58 },
	{ 450, 2128788, 58 },  { 465, 2128864, 58 },  { 480, 2128792, 58 },  { 495, 2128904, 58 },
	{ 510, 2128760, 58 },  { 525, 2128832, 58 },  { 540, 2128856, 58 },  { 555, 2128832, 58 },
	{ 570, 2128708, 58 },  { 585, 2128724, 58 },  { 600, 2128576, 58 },  { 615, 2128796, 58 },
	{ 630, 2128860, 58 },  { 645, 2128604, 58 },  { 660, 2128848, 58 },  { 675, 2128880, 58 },
	{ 690, 2128840, 58 },  { 705, 2128628, 58 },  { 720, 2128612, 58 },  { 735, 2128936, 58 },
	{ 750, 2128888, 58 },  { 765, 2128868, 58 },  { 780, 2128720, 58 },  { 795, 2128600, 58 },
	{ 810, 2128488, 60 },  { 825, 2128852, 67 },  { 840, 2128600, 73 },  { 855, 2128704, 80 },
	{ 883, 2128512, 90 },  { 898, 2128076, 95 },  { 913, 2128080, 100 }, { 928, 2127988, 104 },
	{ 943, 2128112, 104 }, { 958, 2127840, 104 }, { 973, 2127760, 104 }, { 988, 2128016, 104 },
};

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

	/* Steps a minute at a time and a noisy barometer: 6 steps a reading
	 * are a flight, the first reading may be a dip and is not a foot,
	 * and what sturgeon saw is the one floor, once at the top. */
	memset(&f, 0, sizeof f);
	f.coarse = true;
	CHECK(walk(&f, &t, &cm, &steps, 4, 0, 6) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 1, 300, 6) == 0);
	CHECK(walk(&f, &t, &cm, &steps, 2, 0, 6) == 1);
	memset(&f, 0, sizeof f);
	f.coarse = true;
	{
		static const int32_t cm[] = { -300, 0, 0, 0, 0, 0 };
		static const uint32_t st[] = { 0, 20, 40, 60, 80, 100 };
		CHECK(seq(&f, &t, cm, st, 6) == 0);
	}
	memset(&f, 0, sizeof f);
	f.coarse = true;
	unsigned seen = 0, seen_at = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(worn); i++)
		if (floors_feed(&f, t + worn[i].s * 1000, worn[i].p, worn[i].steps)) {
			seen++;
			seen_at = worn[i].s;
		}
	CHECK(seen == 1 && seen_at >= 898 && seen_at <= 943);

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

	/* A walk from rest: a reading as it starts, before its steps count,
	 * then the flight once they do. */
	walking = true;
	now += 10 * 60000;
	floors_poll(now);
	CHECK(starts == 7);
	now += FLOORS_MS;
	fake_steps += 15;
	floors_poll(now);
	walking = false;
	h += 330;
	fake_p = SEA - h * PER_M / 100;
	now += FLOORS_MS;
	floors_poll(now);
	now += FLOORS_MS;
	floors_poll(now);
	CHECK(starts == 9 && added == 3);

	/* Three floors the hub kept while the watch slept, its steps a minute
	 * at a time, more readings than one call gives, all taken in on one
	 * pass. */
	added = 0;
	climbs_hub = true;
	for (unsigned i = 0; i < 14; i++)
		kept[kept_n++] = (struct hub_climb){ 1000000 + i * FLOORS_MS, 300 + i * 3,
						     SEA - (int32_t)(i < 2  ? 0 :
								     i < 11 ? (i - 1) * 110 :
									      990) *
								     PER_M / 100 };
	floors_poll(now + FLOORS_MS);
	CHECK(kept_at == kept_n && added == 3);

	printf(failures ? "floors_test: %d failures\n" : "floors_test: ok\n", failures);
	return failures != 0;
}
