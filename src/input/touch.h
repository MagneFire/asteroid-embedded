#ifndef TOUCH_H
#define TOUCH_H
#include <stdint.h>
#include <stdbool.h>

enum touch_event {
	TOUCH_NONE,
	TOUCH_DOWN,
	TOUCH_MOVE,
	TOUCH_UP,
	TOUCH_PALM
};

struct touch {
	enum touch_event event;
	int x, y;
	bool down;
	/* When the controller reported it, set as it is queued. */
	uint32_t time_ms;
};

bool touch_init(void);
bool touch_poll(struct touch *touch);
void touch_stats(uint32_t *attentions, uint32_t *errors);
void touch_inject(int x0, int y0, int x1, int y1, uint32_t ms);
/* The screen went off or came back: a controller may scan more slowly
 * and report only a wake gesture while the screen is off. Without wakes
 * a touch need not wake the watch at all. */
void touch_suspend(bool wakes);
void touch_resume(void);
/* The application processor takes the controller (on) or gives it
 * back (off). */
void touch_lend(bool to_ap);
/* Before touch_init: the AP has the controller already, so touch_init
 * leaves it alone until touch_lend(false). */
void touch_start_lent(void);
/* How long until the driver has its own work to do, if it has any. */
uint32_t touch_next_ms(void);
#endif
