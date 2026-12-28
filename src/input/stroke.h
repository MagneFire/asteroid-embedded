/* A swipe made up for the console: down, moves and up over its time. */
#ifndef STROKE_H
#define STROKE_H
#include <stdint.h>
#include <stdbool.h>
#include "input/touch.h"

#define STROKE_MOVE_MS 16

struct stroke {
	bool active, down;
	int x0, y0, x1, y1;
	uint32_t start_t, duration_ms, last_t;
};

void stroke_start(struct stroke *stroke, int x0, int y0, int x1, int y1, uint32_t ms);
bool stroke_next(struct stroke *stroke, uint32_t now, struct touch *touch);

#endif
