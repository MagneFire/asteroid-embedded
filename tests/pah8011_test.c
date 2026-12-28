#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "sensors/pah8011.c"
#include "check.h"

static const struct board test_board = {
	.light_pins = { .i2c = { .bus = 1, .sda = 6, .scl = 7, .func = 3, .addr = 0x53 } },
	.heart_rate = true,
	.hr_pins = { .addr = 0x15, .irq = 110 },
};
static const struct board touch_board = {
	.light_pins = { .i2c = { .bus = 1, .sda = 6, .scl = 7, .func = 3, .addr = 0x53 } },
	.heart_rate = true,
	.hr_pins = { .addr = 0x15, .irq = 110, .touch = 95, .touch_mpm = 35 },
};
const struct board *board = &test_board;

static uint8_t regs[5][0x80];
static uint8_t queue[1024];
static unsigned q_head, q_tail;
static bool absent, fail, irq_on, touch_irq_on, mpm_on, mpm_high, line;
static unsigned touch_pull;
static uint8_t cur;
static uint32_t now, xfers, adds;
static int32_t first_add;

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t ms)
{
	now += ms;
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	CHECK(fn == line_up && ((n == 110 && type == GPIO_IRQ_EDGE_RISING) ||
				(n == 95 && type == GPIO_IRQ_EDGE_BOTH)));
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	if (gpio == 95)
		touch_irq_on = enabled;
	else
		irq_on = enabled;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	CHECK((n == 95 || n == 110) && dir == GPIO_INPUT);
	if (n == 95)
		touch_pull = pull;
}

unsigned gpio_get(unsigned n)
{
	CHECK(n == 95);
	return line;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	CHECK(pin == 35);
	mpm_on = level != WAKE_PIN_OFF;
	mpm_high = level == WAKE_PIN_HIGH;
}

void hr_reset(void)
{
}

bool hr_add(int32_t x)
{
	if (!adds++)
		first_add = x;
	return adds % 10 == 0;
}

unsigned hr_get_bpm(uint8_t *quality)
{
	*quality = 2;
	return 72;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(bus == 1 && addr == 0x15 && wn && rn <= 255);
	xfers++;
	if (absent || fail)
		return -2;
	if (wn == 2) {
		if (w[0] == BANK)
			cur = w[1];
		else if (cur == 2 && w[0] == INT_REQ)
			regs[2][INT_REQ] &= (uint8_t)~w[1];
		else if (cur < 5)
			regs[cur][w[0] & 0x7f] = w[1];
		return 0;
	}
	for (unsigned i = 0; i < rn; i++)
		r[i] = cur == 3 ? (q_head < q_tail ? queue[q_head++] : 0) :
				  regs[cur][(w[0] + i) & 0x7f];
	return 0;
}

static void push(uint32_t b, uint32_t c, bool touched, bool good)
{
	uint32_t sum = 0;
	q_head = q_tail = 0;
	for (unsigned i = 0; i < WORDS; i++) {
		uint32_t v = (i % 2 ? c : b) + 2 * i;
		if (i == WORDS - 1)
			v |= touched;
		sum ^= v;
		for (unsigned k = 0; k < 4; k++)
			queue[q_tail++] = (uint8_t)(v >> 8 * k);
	}
	sum ^= !good;
	for (unsigned k = 0; k < 4; k++)
		regs[2][CHECKSUM + k] = (uint8_t)(sum >> 8 * k);
	regs[2][FIFO_COUNT] = WORDS;
	regs[2][INT_REQ] |= INT_FIFO;
	line_up(110);
}

static void poll(void)
{
	now += 10;
	pah8011_poll();
}

int main(void)
{
	absent = true;
	pah8011_init();
	CHECK(!pah8011_is_present());
	uint32_t probed = xfers;
	pah8011_set_enabled(true);
	now += POLL_MS;
	pah8011_poll();
	CHECK(xfers == probed && pah8011_get_contact() == -1 && pah8011_can_power_collapse());
	CHECK(pah8011_get_rate(NULL, NULL) == HUB_NONE);

	absent = false;
	regs[0][ID] = 0x11;
	regs[0][ID + 1] = 0x80;
	regs[1][FIFO_MODE] = 0x03;
	regs[1][INT_MASK] = 0x1f;
	pah8011_init();
	CHECK(pah8011_is_present() && regs[4][POWER_DOWN] == 1);
	CHECK(pah8011_get_contact() == -1);

	pah8011_set_enabled(true);
	CHECK(on && irq_on && !pah8011_can_power_collapse() && regs[4][POWER_DOWN] == 0);
	CHECK(regs[0][0x74] == 0x0c && regs[1][0x74] == 0x01 && regs[1][0x0b] == 0x04 &&
	      regs[1][0x05] == 0x0a && regs[1][0x12] == 0x01);
	CHECK(!(regs[1][CH_B] & 1) && !(regs[1][CH_C] & 1) && !(regs[1][CH_A] & 1));
	CHECK(regs[1][RPT_LO] == WORDS + 1 && regs[1][RPT_HI] == 0 && regs[1][TG] == 1);
	CHECK((regs[1][INT_MODE] & 3) == TOUCH_INT1 && regs[1][INT_MASK] == 0 && fifo_touch);
	CHECK(pah8011_get_contact() == -1);
	poll();
	CHECK(pah8011_get_contact() == 0 && !ppg);

	regs[2][TOUCH_DATA] = TOUCHED;
	line_up(110);
	poll();
	CHECK(pah8011_get_contact() == 1 && ppg && (regs[1][CH_B] & 1) && (regs[1][CH_C] & 1) &&
	      regs[1][0x12] == 0x14);

	/* 1.5 s of frames make 37 or 38 samples at 25 Hz. */
	push(1000000, 2000000, true, true);
	poll();
	CHECK(batches == 1 && adds >= 37 && adds <= 38 && first_add == 0);
	CHECK(regs[2][INT_REQ] == 0 && pah8011_get_contact() == 1);
	unsigned n;
	CHECK(pah8011_get_rate(NULL, &n) == 72 && n >= 3);

	uint32_t before = adds;
	push(1000000, 2000000, true, false);
	poll();
	CHECK(bad_sums == 1 && batches == 1 && adds == before && !based);

	push(1000000, 2000000, true, true);
	regs[2][FIFO_COUNT] = WORDS - 1;
	poll();
	CHECK(batches == 1 && q_head == 0 && regs[2][INT_REQ] == 0);

	regs[2][INT_REQ] = INT_OVER;
	line_up(110);
	uint32_t t0 = now;
	poll();
	CHECK(overflows == 1 && regs[1][FIFO_CLEAR] == 0 && now - t0 >= CLEAR_MS &&
	      regs[2][INT_REQ] == 0);

	push(1000000, 2000000, true, true);
	pending = false;
	poll();
	CHECK(batches == 1);
	now += POLL_MS;
	poll();
	CHECK(batches == 2);

	push(1000000, 2000000, false, true);
	poll();
	CHECK(pah8011_get_contact() == 0 && !ppg && !(regs[1][CH_B] & 1) && regs[1][0x12] == 0x01);
	CHECK(pah8011_get_rate(NULL, NULL) == HUB_NONE);

	fail = true;
	line_up(110);
	poll();
	CHECK(pah8011_get_contact() == -1);
	fail = false;
	regs[2][TOUCH_DATA] = 0;
	line_up(110);
	poll();
	CHECK(pah8011_get_contact() == 0);

	pah8011_set_enabled(false);
	CHECK(!on && !irq_on && regs[4][POWER_DOWN] == 1 && pah8011_get_contact() == -1);
	CHECK(pah8011_can_power_collapse() && pah8011_get_rate(NULL, NULL) == HUB_NONE);

	board = &touch_board;
	pah8011_init();
	CHECK(touch_pull == GPIO_PULL_DOWN && skin_init());
	CHECK(skin_on_wrist() == -1 && skin_next_ms() == UINT32_MAX);
	uint32_t idle = xfers;
	skin_set_enabled(true);
	CHECK(on && !wanted && !irq_on && touch_irq_on && touch_pull == GPIO_PULL_NONE);
	CHECK((regs[1][INT_MODE] & 3) == TOUCH_INT2 && (regs[1][INT_MASK] & MASK_TOUCH));
	CHECK(regs[1][TG] == 1 && regs[1][0x12] == 0x01 && !(regs[1][CH_B] & 1));
	CHECK(mpm_on && mpm_high && pah8011_can_power_collapse() && skin_on_wrist() == -1);
	CHECK(skin_next_ms() == SETTLE_MS);

	line = 1;
	now += SETTLE_MS / 2;
	skin_poll();
	CHECK(skin_on_wrist() == -1);
	now += SETTLE_MS / 2;
	idle = xfers;
	skin_poll();
	pah8011_poll();
	CHECK(skin_on_wrist() == 1 && mpm_on && !mpm_high && xfers == idle);
	CHECK(skin_next_ms() == UINT32_MAX);
	line = 0;
	skin_poll();
	CHECK(skin_on_wrist() == 0 && mpm_high && xfers == idle);

	line = 1;
	skin_poll();
	pah8011_set_enabled(true);
	CHECK(on && irq_on && !pah8011_can_power_collapse() && regs[4][POWER_DOWN] == 0);
	regs[2][TOUCH_DATA] = TOUCHED;
	poll();
	CHECK(pah8011_get_contact() == 1 && ppg && skin_on_wrist() == 1);
	pah8011_set_enabled(false);
	CHECK(on && !ppg && !irq_on && touch_irq_on && !(regs[1][CH_B] & 1));
	CHECK(regs[1][0x12] == 0x01 && pah8011_can_power_collapse() && pah8011_get_contact() == -1);
	CHECK(skin_on_wrist() == 1 && mpm_on);

	skin_set_enabled(false);
	CHECK(!on && regs[4][POWER_DOWN] == 1 && !touch_irq_on && !mpm_on);
	CHECK(touch_pull == GPIO_PULL_DOWN && skin_on_wrist() == -1);
	CHECK(skin_next_ms() == UINT32_MAX);

	fail = true;
	skin_set_enabled(true);
	CHECK(!on && skin_on_wrist() == -1 && skin_next_ms() == RETRY_MS);
	fail = false;
	now += RETRY_MS;
	skin_poll();
	CHECK(on && touch_irq_on);

	printf(failures ? "pah8011_test: %d failures\n" : "pah8011_test: ok\n", failures);
	return failures != 0;
}
