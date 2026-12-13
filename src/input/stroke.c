#include "input/stroke.h"

void stroke_start(struct stroke *s, int x0, int y0, int x1, int y1, uint32_t ms)
{
	*s = (struct stroke){
		.active = true, .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1, .ms = ms ? ms : 1
	};
}

bool stroke_next(struct stroke *s, uint32_t now, struct touch *t)
{
	if (!s->active)
		return false;
	if (!s->down) {
		s->down = true;
		s->t0 = s->last = now;
		*t = (struct touch){ TOUCH_DOWN, s->x0, s->y0, true, now };
	} else if (now - s->t0 >= s->ms) {
		s->active = false;
		*t = (struct touch){ TOUCH_UP, s->x1, s->y1, false, now };
	} else if (now - s->last >= STROKE_MOVE_MS) {
		int32_t f = (int32_t)((now - s->t0) * 1024 / s->ms);
		s->last = now;
		*t = (struct touch){ TOUCH_MOVE, s->x0 + (s->x1 - s->x0) * f / 1024,
				     s->y0 + (s->y1 - s->y0) * f / 1024, true, now };
	} else {
		return false;
	}
	return true;
}
