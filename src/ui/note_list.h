/* The notification list the UI shows, newest first, kept in step with
 * notify's by single row changes, as the UI rebuilds every row on a
 * whole new list. note_list_next takes the seq of each notification,
 * oldest first as notify_get gives them, and gives one change at a time
 * until the rows match: a removal, an insertion of notification index
 * at row, or a clear when the rows cannot be brought in step that way. */
#ifndef NOTE_LIST_H
#define NOTE_LIST_H
#include <stdbool.h>
#include <stdint.h>
#include "notify/notify.h"

enum note_change {
	NOTE_CLEAR,
	NOTE_REMOVE,
	NOTE_INSERT
};

struct note_op {
	enum note_change change;
	unsigned row, index;
};

struct note_list {
	uint32_t seq[NOTIFY_MAX];
	unsigned count;
};

bool note_list_next(struct note_list *shown, const uint32_t *seq, unsigned count,
		    struct note_op *next_op);
#endif
