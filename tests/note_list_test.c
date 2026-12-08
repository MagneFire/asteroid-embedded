/* The UI's notification rows follow notify's list by single changes:
 * a new one is one insertion at the top, a dismissal one removal. */
#include <stdio.h>
#include <string.h>
#include "ui/note_list.h"
#include "check.h"

static struct note_list shown;
static uint32_t rows[NOTIFY_MAX];
static unsigned nrows, inserts, removes, clears;

/* Applies the changes to rows as the UI would, and checks the result. */
static void sync(const uint32_t *seq, unsigned n)
{
	inserts = removes = clears = 0;
	struct note_op op;
	for (unsigned guard = 0; note_list_next(&shown, seq, n, &op); guard++) {
		CHECK(guard < 3 * NOTIFY_MAX);
		if (guard >= 3 * NOTIFY_MAX)
			return;
		if (op.change == NOTE_CLEAR) {
			nrows = 0;
			clears++;
		} else if (op.change == NOTE_REMOVE) {
			CHECK(op.row < nrows);
			memmove(&rows[op.row], &rows[op.row + 1],
				(nrows - op.row - 1) * sizeof rows[0]);
			nrows--;
			removes++;
		} else {
			CHECK(op.row <= nrows && nrows < NOTIFY_MAX && op.index < n);
			memmove(&rows[op.row + 1], &rows[op.row],
				(nrows - op.row) * sizeof rows[0]);
			rows[op.row] = seq[op.index];
			nrows++;
			inserts++;
		}
	}
	CHECK(nrows == n);
	for (unsigned k = 0; k < n && k < nrows; k++)
		CHECK(rows[k] == seq[n - 1 - k]);
}

int main(void)
{
	uint32_t seq[NOTIFY_MAX];
	unsigned n = 0;

	/* Each new one is one insertion at the top. */
	for (n = 1; n <= 5; n++) {
		seq[n - 1] = n * 10;
		sync(seq, n);
		CHECK(inserts == 1 && !removes && !clears && rows[0] == n * 10);
	}
	n = 5;
	sync(seq, n);
	CHECK(!inserts && !removes && !clears);

	/* A dismissal in the middle is one removal. */
	memmove(&seq[2], &seq[3], 2 * sizeof seq[0]);
	n = 4;
	sync(seq, n);
	CHECK(removes == 1 && !inserts && !clears);

	/* An update moves it to the top: one removal and one insertion. */
	seq[0] = seq[1];
	seq[1] = seq[2];
	seq[2] = seq[3];
	seq[3] = 99;
	sync(seq, n);
	CHECK(removes == 1 && inserts == 1 && !clears && rows[0] == 99);

	/* A full list drops its oldest for a new one. */
	for (unsigned i = 0; i < NOTIFY_MAX; i++)
		seq[i] = 100 + i;
	n = NOTIFY_MAX;
	sync(seq, n);
	memmove(&seq[0], &seq[1], (NOTIFY_MAX - 1) * sizeof seq[0]);
	seq[NOTIFY_MAX - 1] = 200;
	sync(seq, n);
	CHECK(removes == 1 && inserts == 1 && !clears);

	/* Dismiss all clears at once. */
	sync(seq, 0);
	CHECK(clears == 1 && !removes && !inserts);

	/* Dismissing the only row removes it rather than clearing. */
	seq[0] = 301;
	sync(seq, 1);
	CHECK(inserts == 1 && !removes && !clears);
	sync(seq, 0);
	CHECK(removes == 1 && !inserts && !clears);

	/* Multiple dismissals and arrivals in one pass sync cleanly. */
	seq[0] = 401;
	seq[1] = 402;
	seq[2] = 403;
	sync(seq, 3);
	seq[0] = 402;
	seq[1] = 404;
	seq[2] = 405;
	sync(seq, 3);
	CHECK(removes == 2 && inserts == 2 && !clears && rows[0] == 405 && rows[2] == 402);

	/* Rows out of notify's order start over. */
	seq[0] = 1;
	seq[1] = 2;
	sync(seq, 2);
	shown.seq[0] = 1;
	shown.seq[1] = 2;
	rows[0] = 1;
	rows[1] = 2;
	sync(seq, 2);
	CHECK(clears == 1 && inserts == 2);

	if (failures)
		return 1;
	puts("note_list_test: ok");
	return 0;
}
