#include "input/stroke.h"

void stroke_start(struct stroke *s, int x0, int y0, int x1, int y1, uint32_t ms)
{
	*s = (struct stroke){
		.active = true, .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1, .duration_ms = ms ? ms : 1
	};
}

bool stroke_next(struct stroke *s, uint32_t now, struct touch *t)
{
	if (!s->active)
		return false;
	if (!s->down) {
		s->down = true;
		s->start_t = s->last_t = now;
		*t = (struct touch){ TOUCH_DOWN, s->x0, s->y0, true, now };
	} else if (now - s->start_t >= s->duration_ms) {
		s->active = false;
		*t = (struct touch){ TOUCH_UP, s->x1, s->y1, false, now };
	} else if (now - s->last_t >= STROKE_MOVE_MS) {
		int32_t progress = (int32_t)((now - s->start_t) * 1024 / s->duration_ms);
		s->last_t = now;
		*t = (struct touch){ TOUCH_MOVE, s->x0 + (s->x1 - s->x0) * progress / 1024,
				     s->y0 + (s->y1 - s->y0) * progress / 1024, true, now };
	} else {
		return false;
	}
	return true;
}
