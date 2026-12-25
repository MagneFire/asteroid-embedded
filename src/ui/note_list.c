#include <string.h>
#include "ui/note_list.h"

static bool listed(const uint32_t *seq, unsigned n, uint32_t s)
{
	for (unsigned i = 0; i < n; i++)
		if (seq[i] == s)
			return true;
	return false;
}

/* Whether the rows are in the order of seq, newest first, some left out. */
static bool in_order(const struct note_list *shown, const uint32_t *seq, unsigned n)
{
	unsigned k = 0;
	for (unsigned r = 0; r < shown->count; r++, k++) {
		while (k < n && seq[n - 1 - k] != shown->seq[r])
			k++;
		if (k == n)
			return false;
	}
	return true;
}

bool note_list_next(struct note_list *shown, const uint32_t *seq, unsigned n, struct note_op *op)
{
	if (n > NOTIFY_MAX)
		n = NOTIFY_MAX;
	if (!n && shown->count > 1) {
		shown->count = 0;
		*op = (struct note_op){ .change = NOTE_CLEAR };
		return true;
	}
	for (unsigned r = 0; r < shown->count; r++) {
		if (listed(seq, n, shown->seq[r]))
			continue;
		memmove(&shown->seq[r], &shown->seq[r + 1],
			(shown->count - r - 1) * sizeof shown->seq[0]);
		shown->count--;
		*op = (struct note_op){ .change = NOTE_REMOVE, .row = r };
		return true;
	}
	if (!in_order(shown, seq, n)) {
		shown->count = 0;
		*op = (struct note_op){ .change = NOTE_CLEAR };
		return true;
	}
	for (unsigned k = 0; k < n; k++) {
		if (k < shown->count && shown->seq[k] == seq[n - 1 - k])
			continue;
		memmove(&shown->seq[k + 1], &shown->seq[k],
			(shown->count - k) * sizeof shown->seq[0]);
		shown->seq[k] = seq[n - 1 - k];
		shown->count++;
		*op = (struct note_op){ .change = NOTE_INSERT, .row = k, .index = n - 1 - k };
		return true;
	}
	return false;
}
