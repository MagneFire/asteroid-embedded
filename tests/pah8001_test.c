/* lenok's PAH8001 against a fake chip: its skin detection, and a bus
 * that fails reading it, which leaves it unknown, not the last answer. */
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "sensors/pah8001.c"
#include "check.h"

static const struct board test_board = {
	.hr_pins = { .addr = 0x33, .power = 64, .power_down_gpio = 65 },
};
const struct board *board = &test_board;

/* Each bank's registers; fail_touch fails the TOUCH read alone. */
static uint8_t regs[2][0x80];
static bool fail, fail_touch;
static uint8_t cur;
static uint32_t now;
static unsigned resets, adds;

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t ms)
{
	now += ms;
}

void gpio_set(unsigned n, unsigned v)
{
}

void hr_reset(void)
{
	resets++;
}

bool hr_add(int32_t x)
{
	adds++;
	return false;
}

unsigned hr_get_bpm(uint8_t *quality)
{
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(addr == 0x33 && wn);
	if (fail)
		return -2;
	if (wn == 2) {
		if (w[0] == BANK)
			cur = w[1] & 1;
		else
			regs[cur][w[0] & 0x7f] = w[1];
		return 0;
	}
	if (fail_touch && cur == 0 && w[0] == TOUCH)
		return -2;
	for (unsigned i = 0; i < rn; i++)
		r[i] = regs[cur][(w[0] + i) & 0x7f];
	return 0;
}

static int poll(void)
{
	now += POLL_MS;
	pah8001_poll();
	return pah8001_get_contact();
}

int main(void)
{
	regs[0][ID] = PRODUCT_ID;
	pah8001_init();
	CHECK(present);
	CHECK(pah8001_get_contact() == -1);

	/* On, unknown until the first read. */
	pah8001_set_enabled(true);
	CHECK(pah8001_get_contact() == -1);
	regs[0][TOUCH] = 0;
	CHECK(poll() == 0);
	regs[0][TOUCH] = TOUCHED;
	CHECK(poll() == 1);

	/* The read fails: unknown, not still skin. */
	fail_touch = true;
	CHECK(poll() == -1);
	fail_touch = false;
	CHECK(poll() == 1);

	/* No skin, then a bus that fails: unknown, not still none. */
	regs[0][TOUCH] = 0;
	CHECK(poll() == 0);
	fail = true;
	CHECK(poll() == -1);
	CHECK(poll() == -1);
	fail = false;
	CHECK(poll() == 0);

	/* Off: unknown. */
	pah8001_set_enabled(false);
	CHECK(pah8001_get_contact() == -1);

	CHECK(pah8001_can_power_collapse());
	pah8001_set_enabled(true);
	CHECK(!pah8001_can_power_collapse() && pah8001_get_contact() == -1);
	pah8001_set_enabled(false);
	CHECK(pah8001_can_power_collapse());

	pah8001_set_enabled(true);
	regs[1][READY] = 1;
	regs[0][TOUCH] = 0;
	adds = 0;
	CHECK(poll() == 0 && !adds && frames == 0 && asleep && step == 10);

	regs[0][TOUCH] = TOUCHED;
	CHECK(poll() == 1 && !asleep && step == STEP_TOUCH && regs[0][OP_MODE] == 0x98 &&
	      regs[1][LED_STEP] == (LED_BASE | STEP_TOUCH));
	CHECK(frames == 1 && adds);
	CHECK(poll() == 1 && frames == 2);

	unsigned before = resets, seen = frames;
	regs[0][TOUCH] = 0;
	CHECK(poll() == 0 && resets > before && rate == HUB_NONE && frames == seen);
	CHECK(poll() == 0 && frames == seen && asleep && step == STEP_IDLE);
	CHECK(regs[0][OP_MODE] == 0xb8 && regs[1][LED_STEP] == (LED_BASE | STEP_IDLE));
	pah8001_set_enabled(false);
	CHECK(pah8001_get_contact() == -1 && pah8001_can_power_collapse());

	printf(failures ? "pah8001_test: %d failures\n" : "pah8001_test: ok\n", failures);
	return failures != 0;
}
