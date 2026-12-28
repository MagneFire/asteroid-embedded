/* The console's made-up swipe. */
#include <stdio.h>
#include "input/stroke.h"
#include "check.h"

int main(void)
{
	struct stroke s;
	struct touch t;
	uint32_t now = 5000;

	/* Down at the start, a move every STROKE_MOVE_MS along the line,
	 * up at the end. */
	stroke_start(&s, 100, 200, 300, 100, 160);
	CHECK(s.active && stroke_next(&s, now, &t));
	CHECK(t.event == TOUCH_DOWN && t.x == 100 && t.y == 200 && t.down && t.reported_t == now);
	CHECK(!stroke_next(&s, now + STROKE_MOVE_MS - 1, &t));
	int moves = 0;
	for (uint32_t ms = STROKE_MOVE_MS; ms < 160; ms++) {
		if (!stroke_next(&s, now + ms, &t))
			continue;
		moves++;
		CHECK(t.event == TOUCH_MOVE && t.down && ms % STROKE_MOVE_MS == 0);
		int f = (int)(ms * 1024 / 160);
		CHECK(t.x == 100 + 200 * f / 1024 && t.y == 200 - 100 * f / 1024);
	}
	CHECK(moves == 9 && s.active);
	CHECK(stroke_next(&s, now + 160, &t));
	CHECK(t.event == TOUCH_UP && t.x == 300 && t.y == 100 && !t.down);
	CHECK(!s.active && !stroke_next(&s, now + 200, &t));

	/* With no time it is a tap: up at the next poll. */
	stroke_start(&s, 10, 20, 30, 40, 0);
	CHECK(stroke_next(&s, now, &t) && t.event == TOUCH_DOWN);
	CHECK(!stroke_next(&s, now, &t));
	CHECK(stroke_next(&s, now + 1, &t) && t.event == TOUCH_UP && t.x == 30 && t.y == 40);
	CHECK(!s.active);

	if (failures)
		return 1;
	printf("stroke_test: ok\n");
	return 0;
}
