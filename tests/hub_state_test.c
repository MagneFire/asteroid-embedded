#include <stdio.h>
#include "asteroid.h"
#include "sensors/hub.h"
#include "check.h"

static struct board test_board;
const struct board *board = &test_board;
bool board_assumed;

static struct device_state got_now, got_was;
static unsigned calls;

static void fake_device_changed(struct device_state now, struct device_state was)
{
	got_now = now;
	got_was = was;
	calls++;
}

int setting_get(enum setting s)
{
	return 0;
}

void floors_status(say_fn say)
{
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return -1;
}

static const struct hub_driver with_op = { .device_changed = fake_device_changed },
			       without_op = { 0 };

int main(void)
{
	struct device_state on = { .awake = true, .screen = DEVICE_SCREEN_ON },
			    off = { .awake = false, .screen = DEVICE_SCREEN_ON };
	/* Passed on even as the initial state, for a hub that needs its screen. */
	test_board.hub = &with_op;
	hub_device_changed(on);
	CHECK(calls == 1 && got_now.awake && got_was.awake);
	test_board.hub = NULL;
	hub_device_changed(off);
	test_board.hub = &without_op;
	hub_device_changed(on);
	test_board.hub = &with_op;
	calls = 0;
	hub_device_changed(on);
	CHECK(calls == 0);
	hub_device_changed(off);
	CHECK(calls == 1 && !got_now.awake && got_was.awake);
	hub_device_changed(off);
	CHECK(calls == 1);
	struct device_state face = off;
	face.screen = DEVICE_SCREEN_AMBIENT;
	hub_device_changed(face);
	CHECK(calls == 2 && got_now.screen == DEVICE_SCREEN_AMBIENT && !got_was.awake &&
	      got_was.screen == DEVICE_SCREEN_ON);
	struct device_state lent = face;
	lent.lent = true;
	lent.wrist = 2;
	hub_device_changed(lent);
	CHECK(calls == 3 && got_now.lent && got_now.wrist == 2 && !got_was.lent);
	hub_device_changed(on);
	CHECK(calls == 4 && got_now.awake && got_was.lent);
	puts(failures ? "hub_state_test: FAILED" : "hub_state_test: ok");
	return failures != 0;
}
