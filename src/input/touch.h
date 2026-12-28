#ifndef TOUCH_H
#define TOUCH_H
#include <stdint.h>
#include <stdbool.h>
#include "asteroid.h"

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
	uint32_t reported_t;
};

#define TOUCH_QUEUE_LEN 16

/* Touches on their way from a driver's interrupt to its poll. A push from
 * the main loop needs interrupts off, a pop does not. */
struct touch_queue {
	struct touch touches[TOUCH_QUEUE_LEN];
	volatile unsigned head, tail;
};

static inline bool touch_queue_is_empty(const struct touch_queue *queue)
{
	return queue->tail == queue->head;
}

/* False when the queue is full and the touch is lost. */
static inline bool touch_queue_push(struct touch_queue *queue, const struct touch *touch)
{
	unsigned next = (queue->head + 1) % TOUCH_QUEUE_LEN;
	if (next == queue->tail)
		return false;
	queue->touches[queue->head] = *touch;
	queue->touches[queue->head].reported_t = time_ms();
	barrier();
	queue->head = next;
	return true;
}

static inline bool touch_queue_pop(struct touch_queue *queue, struct touch *touch)
{
	if (touch_queue_is_empty(queue))
		return false;
	barrier();
	*touch = queue->touches[queue->tail];
	barrier();
	queue->tail = (queue->tail + 1) % TOUCH_QUEUE_LEN;
	return true;
}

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
uint32_t touch_get_next_ms(void);
#endif
