/* Screen orientation from accelerometer samples and display rotation:
 * a touch lands on the pixel of the picture that the turned buffer
 * shows there, quarter turns are exact, and the turn goes the shorter
 * way round. */
#include <stdio.h>
#include <math.h>
#include "sensors/orient.h"
#include "ui/rotation.h"
#include "check.h"

#define N 7

/* Feeds the sample every 100 ms for ms and returns the last angle. */
static int hold(struct orient *o, int16_t x, int16_t y, int16_t z, uint32_t *t, uint32_t ms)
{
	const int16_t v[3] = { x, y, z };
	int a = o->angle;
	for (uint32_t i = 0; i <= ms / 100; i++, *t += 100)
		a = orient_update(o, v, *t);
	return a;
}

static void orient_tests(void)
{
	struct orient o;
	uint32_t t = 1000;
	orient_reset(&o);
	CHECK(o.angle == 0);
	CHECK(hold(&o, 0, 2048, 0, &t, 1000) == 0);
	CHECK(hold(&o, 2048, 0, 0, &t, ORIENT_HOLD_MS - 100) == 0);
	CHECK(hold(&o, 2048, 0, 0, &t, 200) == 90);
	CHECK(hold(&o, 0, -2048, 0, &t, 1000) == 180);
	CHECK(hold(&o, -2048, 0, 0, &t, 1000) == 270);
	CHECK(hold(&o, 1400, 1400, 0, &t, 2000) == 270);
	CHECK(hold(&o, 100, 200, 2048, &t, ORIENT_HOLD_MS - 100) == 270);
	CHECK(hold(&o, 100, 200, 2048, &t, 200) == 0);
	CHECK(hold(&o, 1448, 0, 1448, &t, 1000) == 90);
	CHECK(hold(&o, 1000, 0, 2048, &t, 1000) == 0);
	hold(&o, 0, -2048, 0, &t, 1000);
	CHECK(hold(&o, 0, 100, -2048, &t, 1000) == 0);

	/* A brief turn does not count: the hold starts over. */
	orient_reset(&o);
	t = 0;
	hold(&o, 2048, 0, 0, &t, 200);
	hold(&o, 0, 2048, 0, &t, 100);
	CHECK(hold(&o, 2048, 0, 0, &t, 200) == 0);

	/* The hold is timed across the millisecond counter's wrap. */
	orient_reset(&o);
	t = UINT32_MAX - 199;
	CHECK(hold(&o, 2048, 0, 0, &t, ORIENT_HOLD_MS) == 90);
}

/* Every pixel of a w by h picture, turned in place, shows what a touch
 * there lands on. */
static void turns_and_touches(int w, int h, int degrees)
{
	uint32_t buf[N * (N + 2)];
	rotation_set(degrees, 0);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			buf[y * (N + 2) + x] = (uint32_t)(y * w + x);
	rotation_buffer(buf, N + 2);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			int px = x, py = y;
			rotation_touch(&px, &py);
			if (buf[y * (N + 2) + x] != (uint32_t)(py * w + px)) {
				fprintf(stderr,
					"%dx%d at %d degrees: (%d,%d) shows %u, touches (%d,%d)\n",
					w, h, degrees, x, y, buf[y * (N + 2) + x], px, py);
				failures++;
				return;
			}
		}
}

/* A rectangle turns upside down and back at once, never sideways. */
static void rectangle(int w, int h)
{
	float c, s;
	rotation_init(w, h);
	rotation_set(0, 0);
	turns_and_touches(w, h, 180);
	CHECK(rotation_get_angle() == 180 && !rotation_is_animating(0));
	rotation_turn(0, &c, &s);
	CHECK(c == -1.0f && s == 0.0f);
	rotation_set(90, 100);
	CHECK(rotation_get_angle() == 180);
	rotation_set(270, 200);
	CHECK(rotation_get_angle() == 180);
	turns_and_touches(w, h, 0);
	CHECK(rotation_get_angle() == 0);
	int x = 0, y = 0;
	rotation_set(180, 300);
	rotation_touch(&x, &y);
	CHECK(x == w - 1 && y == h - 1);
	rotation_hold(90, 400);
	CHECK(rotation_get_angle() == 180);
	rotation_hold(-1, 500);
	rotation_set(0, 600);
}

int main(void)
{
	orient_tests();

	float c, s;
	rectangle(N - 2, N);
	rectangle(N, N - 3);
	rotation_init(N, N);
	turns_and_touches(N, N, 90);
	turns_and_touches(N, N, 180);
	turns_and_touches(N, N, 270);
	turns_and_touches(N, N, 0);

	/* Clockwise: at 90 degrees the picture's top is on the right. */
	rotation_set(90, 0);
	int x = N - 1, y = N / 2;
	rotation_touch(&x, &y);
	CHECK(x == N / 2 && y == 0);

	rotation_set(0, 1000);
	rotation_set(90, 2000);
	rotation_turn(2000 + ROTATION_MS, &c, &s);
	CHECK(c == 0.0f && s == 1.0f);
	CHECK(!rotation_is_animating(2000 + ROTATION_MS));
	rotation_set(180, 3000);
	rotation_turn(3000 + ROTATION_MS, &c, &s);
	CHECK(c == -1.0f && s == 0.0f);

	/* Halfway in time is three quarters of the way, eased out. */
	rotation_set(0, 4000);
	rotation_set(90, 5000);
	CHECK(rotation_is_animating(5000 + ROTATION_MS / 2));
	rotation_turn(5000 + ROTATION_MS / 2, &c, &s);
	float a = 67.5f * 3.14159265f / 180.0f;
	CHECK(fabsf(c - cosf(a)) < 1e-3f && fabsf(s - sinf(a)) < 1e-3f);

	/* From 270 to 0 the short way: through 315, not 135. */
	rotation_set(270, 6000);
	rotation_set(0, 7000);
	rotation_turn(7000 + ROTATION_MS / 2, &c, &s);
	a = 337.5f * 3.14159265f / 180.0f;
	CHECK(fabsf(c - cosf(a)) < 1e-3f && fabsf(s - sinf(a)) < 1e-3f);

	if (failures)
		return 1;
	printf("rotation_test: ok\n");
	return 0;
}
