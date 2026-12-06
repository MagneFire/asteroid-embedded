/* lenok's PAH8001 against a fake chip: its skin detection, and a bus
 * that fails reading it, which leaves it unknown, not the last answer. */
#include <stdio.h>
#include <string.h>
#include "sensors/pah8001.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board test_board = {
	.hr_pins = { .addr = 0x33, .power = 64, .pd = 65 },
};
const struct board *board = &test_board;

/* Each bank's registers; fail_touch fails the TOUCH read alone. */
static uint8_t regs[2][0x80];
static bool fail, fail_touch;
static uint8_t cur;
static uint32_t now;

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t ms)
{
	now += ms;
}

void log_printf(const char *fmt, ...)
{
}

void wdt_feed(void)
{
}

void gpio_set(unsigned n, unsigned v)
{
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
}

void hr_reset(void)
{
}

bool hr_add(int32_t x)
{
	return false;
}

unsigned hr_bpm(uint8_t *q)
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
	return pah8001_contact();
}

int main(void)
{
	regs[0][ID] = PRODUCT_ID;
	pah8001_init();
	CHECK(present);
	CHECK(pah8001_contact() == -1);

	/* On, unknown until the first read. */
	pah8001_on(true);
	CHECK(pah8001_contact() == -1);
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
	pah8001_on(false);
	CHECK(pah8001_contact() == -1);

	printf(failures ? "pah8001_test: %d failures\n" : "pah8001_test: ok\n", failures);
	return failures != 0;
}
