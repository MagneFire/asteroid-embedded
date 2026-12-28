#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "check.h"

static const struct board narwhal = {
	.hands_pins = { .i2c = { .bus = 4, .addr = 0x48 }, .reset = 33 },
};
const struct board *board = &narwhal;

static uint8_t last[9];
static unsigned last_n, writes;

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	if (!rn) {
		memcpy(last, w, wn);
		last_n = wn;
		writes++;
		return 0;
	}
	memset(r, 0, rn);
	r[0] = (uint8_t)(rn - 1);
	if (w[0] == 5)
		r[2] = 16;
	if (w[0] == 15)
		r[1] = 5;
	return 0;
}

void gpio_set(unsigned n, unsigned v)
{
}

uint32_t rtc_read(void)
{
	return 0;
}

static bool wrote(unsigned n, const uint8_t *want)
{
	return last_n == n && !memcmp(last, want, n);
}

static void moves(void)
{
	CHECK(hands_sop716.init());
	hands_sop716.move(45, 135, 0);
	CHECK(wrote(5, (const uint8_t[]){ 4, 2, 45, 135, 0 }));
	hands_sop716.move(3, 6, HANDS_FORCE_DIR | HANDS_CCW | 0x08);
	CHECK(wrote(5, (const uint8_t[]){ 4, 2, 3, 6, 0x30 }));
	hands_sop716.move_one(1, 90, HANDS_ACCEL);
	CHECK(wrote(5, (const uint8_t[]){ 4, 1, 1, 90, 0x80 }));
	hands_sop716.move_one(0, 179, HANDS_QUEUE);
	CHECK(wrote(5, (const uint8_t[]){ 4, 1, 0, 179, 0x40 }));
	unsigned n = writes;
	hands_sop716.move_one(2, 0, 0);
	hands_sop716.move_one(0, 180, 0);
	hands_sop716.move(180, 0, 0);
	CHECK(writes == n);
}

/* Back to the time is the watch mode command, a time of 255:255. */
static void back_to_time(void)
{
	hands_sop716.move(0, 0, 0);
	hands_sop716.aside(false);
	CHECK(wrote(9, (const uint8_t[]){ 8, 0, 0xff, 0xff, 0, 0, 0, 0, 0 }));
}

int main(void)
{
	moves();
	back_to_time();
	if (failures)
		return 1;
	printf("sop716_test: ok\n");
	return 0;
}
