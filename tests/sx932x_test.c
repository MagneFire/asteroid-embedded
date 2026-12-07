/* beluga's SX932x wear sensor against a fake chip: the ID, the set-up,
 * the compensation after it, the proximity status and its debounce, the
 * AP holding the bus, a bus that fails and the backoff, and the sensor
 * turned off. */
#include <stdio.h>
#include <string.h>
#include "sensors/sx932x.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board test_board = {
	.wear_i2c = { .bus = 0, .sda = 6, .scl = 5, .func = 0, .addr = 0x28 },
};
const struct board *board = &test_board;

static uint8_t regs[0x100];
/* fail: every transfer; fail_status: reads of the status; fail_write:
 * the write of that number. comp: STAT2 once the phases are on. */
static bool fail, fail_status, lent;
static enum off_wrist_state wrist_state;
static unsigned transfers, writes, resets, fail_write;
static uint8_t comp;
static uint32_t now;

enum off_wrist_state power_off_wrist(void)
{
	return wrist_state;
}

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

bool power_display_lent(void)
{
	return lent;
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	CHECK(!lent && bus == 0 && sda == 6 && scl == 5);
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(!lent && bus == 0 && addr == 0x28 && wn);
	transfers++;
	if (fail)
		return -2;
	if (wn == 2) {
		writes++;
		if (writes == fail_write)
			return -2;
		if (w[0] == SX932X_GNRL_CTRL1 && (w[1] & SX932X_PHASES))
			regs[SX932X_STAT2] = comp;
		if (w[0] == SX932X_RESET && w[1] == SX932X_RESET_CODE) {
			resets++;
			/* The status is what the chip senses. */
			uint8_t id = regs[SX932X_WHOAMI], stat = regs[SX932X_STAT0];
			memset(regs, 0, sizeof regs);
			regs[SX932X_WHOAMI] = id;
			regs[SX932X_STAT0] = stat;
		} else {
			regs[w[0]] = w[1];
		}
		return 0;
	}
	if (fail_status && (w[0] == SX932X_STAT0 || w[0] == SX932X_STAT2))
		return -2;
	for (unsigned i = 0; i < rn; i++)
		r[i] = regs[w[0] + i];
	return 0;
}

static int poll(uint32_t ms)
{
	now += ms;
	wear_sx932x.poll();
	return wear_sx932x.on_wrist();
}

static void say(const char *fmt, ...)
{
}

int main(void)
{
	CHECK(sx932x_id_ok(0x22) && sx932x_id_ok(0x23) && sx932x_id_ok(0x24));
	CHECK(!sx932x_id_ok(0x00) && !sx932x_id_ok(0xff));
	CHECK(sx932x_worn(0x02) == 1 && sx932x_worn(0x04) == 1 && sx932x_worn(0x06) == 1);
	CHECK(sx932x_worn(0x00) == 0 && sx932x_worn(0x01) == 0 && sx932x_worn(0xf8) == 0);

	/* The start does not touch the bus, as the AP may have it. */
	regs[SX932X_WHOAMI] = 0x23;
	CHECK(wear_sx932x.init());
	CHECK(transfers == 0);
	CHECK(wear_sx932x.on_wrist() == -1);

	/* While the AP has the bus, nothing. */
	lent = true;
	CHECK(poll(1000) == -1);
	CHECK(transfers == 0);
	wear_sx932x.status(say);
	CHECK(transfers == 0);
	lent = false;

	/* Set up on the first pass: reset, the table with the interrupts
	 * masked, the phases on last; then the compensation and the status
	 * read at once, which alone does not count. */
	regs[SX932X_STAT0] = 0x00;
	CHECK(poll(0) == -1);
	CHECK(resets == 1);
	CHECK(writes == 1 + ARRAY_SIZE(setup));
	CHECK(transfers == 1 + writes + 1 + 2);
	CHECK(regs[SX932X_IRQ_MSK] == 0);
	CHECK(regs[SX932X_GNRL_CTRL1] == (SX932X_CTRL1_OFF | SX932X_PHASES));
	CHECK(regs[0x10] == 0x14 && regs[0x36] == 0x2d && regs[0x37] == 0x18);
	CHECK(worn == -1 && settled);

	/* A second reading that agrees counts; not worn since the set-up,
	 * not yet off. Read at most each second, the status alone. */
	unsigned before = transfers;
	CHECK(poll(500) == -1);
	CHECK(transfers == before);
	CHECK(poll(500) == -1);
	CHECK(transfers == before + 1 && worn == 0);
	regs[SX932X_STAT0] = 0x04;
	CHECK(poll(1000) == -1);
	CHECK(poll(1000) == 1);
	regs[SX932X_STAT0] = 0x02;
	CHECK(poll(1000) == 1);
	/* One reading off is a glitch. */
	regs[SX932X_STAT0] = 0x00;
	CHECK(poll(1000) == 1);
	regs[SX932X_STAT0] = 0x06;
	CHECK(poll(1000) == 1);
	regs[SX932X_STAT0] = 0x00;
	CHECK(poll(1000) == 1);
	CHECK(poll(1000) == 0);
	regs[SX932X_STAT0] = 0x01;
	CHECK(poll(1000) == 0);

	/* The status reads each scanned phase. */
	before = transfers;
	wear_sx932x.status(say);
	CHECK(transfers == before + 2 * 5);

	/* Lent and back: unknown meanwhile, set up again after; nothing
	 * counts until the compensation is done. */
	lent = true;
	CHECK(poll(1000) == -1);
	lent = false;
	comp = SX932X_PHASES;
	regs[SX932X_STAT0] = 0x04;
	CHECK(poll(1000) == -1);
	CHECK(resets == 2 && !settled);
	before = transfers;
	CHECK(poll(1000) == -1);
	CHECK(transfers == before + 1 && next == -1);
	regs[SX932X_STAT2] = 0;
	comp = 0;
	CHECK(poll(1000) == -1);
	CHECK(transfers == before + 3 && settled);
	CHECK(poll(1000) == 1);
	CHECK(transfers == before + 4);

	/* A failed read: unknown, set up again a second later, then every
	 * time twice as long, up to RETRY_MAX_MS. */
	fail = true;
	CHECK(poll(1000) == -1);
	before = transfers;
	CHECK(poll(999) == -1);
	CHECK(transfers == before);
	CHECK(poll(1) == -1);
	CHECK(transfers == before + 1);
	CHECK(poll(1999) == -1);
	CHECK(transfers == before + 1);
	CHECK(poll(1) == -1);
	CHECK(transfers == before + 2);
	for (uint32_t wait = 4000; wait <= 4 * RETRY_MAX_MS; wait *= 2)
		CHECK(poll(wait < RETRY_MAX_MS ? wait : RETRY_MAX_MS) == -1);
	CHECK(retry_ms == RETRY_MAX_MS);
	before = transfers;
	CHECK(poll(RETRY_MAX_MS - 1) == -1);
	CHECK(transfers == before);
	/* Set up again, the backoff holds until a status is read. */
	fail = false;
	CHECK(poll(1) == -1);
	CHECK(resets == 3 && retry_ms == RETRY_MS);
	CHECK(poll(1000) == 1);

	/* Set up, but the status cannot be read: longer each time too. */
	fail_status = true;
	CHECK(poll(1000) == -1);
	CHECK(retry_ms == RETRY_MS);
	CHECK(poll(RETRY_MS) == -1);
	CHECK(resets == 4 && retry_ms == 2 * RETRY_MS);
	CHECK(poll(2 * RETRY_MS) == -1);
	CHECK(resets == 5 && retry_ms == 4 * RETRY_MS);
	fail_status = false;
	CHECK(poll(4 * RETRY_MS) == -1);
	CHECK(resets == 6 && retry_ms == RETRY_MS);
	CHECK(poll(1000) == 1);

	/* A set-up that fails half way through the table: the next one
	 * starts from the reset again. */
	lent = true;
	CHECK(poll(1000) == -1);
	lent = false;
	fail_write = writes + 10;
	unsigned w0 = writes;
	CHECK(poll(1000) == -1);
	CHECK(resets == 7 && writes == w0 + 10 && !ready);
	fail_write = 0;
	w0 = writes;
	CHECK(poll(2 * RETRY_MS) == -1);
	CHECK(resets == 8 && writes == w0 + 1 + ARRAY_SIZE(setup) && ready);
	CHECK(poll(1000) == 1);

	/* Lent during a backoff: back from the AP, set up at once. */
	fail = true;
	CHECK(poll(1000) == -1);
	CHECK(poll(RETRY_MS) == -1);
	CHECK(poll(2 * RETRY_MS) == -1);
	CHECK(retry_ms == 4 * RETRY_MS);
	fail = false;
	lent = true;
	CHECK(poll(1) == -1);
	CHECK(retry_ms == RETRY_MS && !tried);
	lent = false;
	CHECK(poll(1) == -1);
	CHECK(resets == 9 && ready);
	CHECK(poll(1000) == 1);

	/* Turned off: the phases stop, nothing is read, once. */
	wear_sx932x.enable(false);
	CHECK(regs[SX932X_GNRL_CTRL1] == SX932X_CTRL1_OFF && stopped);
	CHECK(wear_sx932x.on_wrist() == -1);
	before = transfers;
	wear_sx932x.enable(false);
	CHECK(poll(5000) == -1);
	CHECK(transfers == before);
	/* Lent while off, and back: stopped again, as the AP may have
	 * turned it on. */
	lent = true;
	wear_sx932x.enable(false);
	CHECK(transfers == before && !stopped);
	lent = false;
	regs[SX932X_GNRL_CTRL1] = SX932X_CTRL1_OFF | SX932X_PHASES;
	wear_sx932x.enable(false);
	CHECK(regs[SX932X_GNRL_CTRL1] == SX932X_CTRL1_OFF && stopped);
	/* A bus that fails: tried again later, then longer each time. */
	lent = true;
	wear_sx932x.enable(false);
	lent = false;
	fail = true;
	wear_sx932x.enable(false);
	before = transfers;
	now += 2 * RETRY_MS - 1;
	wear_sx932x.enable(false);
	CHECK(transfers == before && !stopped);
	fail = false;
	now += 1;
	wear_sx932x.enable(false);
	CHECK(stopped);
	/* On again: set up on the next pass. */
	wear_sx932x.enable(true);
	CHECK(wear_sx932x.next_ms() == UINT32_MAX);
	CHECK(poll(0) == -1);
	CHECK(resets == 10 && ready);
	/* Unconfirmed first reading: wake within POLL_MS to confirm. */
	CHECK(wear_sx932x.next_ms() <= POLL_MS);
	CHECK(poll(1000) == 1);
	/* Settled and confirmed: ASLEEP_MS, or DEEP_MS on a shelf. */
	CHECK(wear_sx932x.next_ms() == ASLEEP_MS);
	wrist_state = OFF_WRIST_DEEP;
	CHECK(wear_sx932x.next_ms() == DEEP_MS);
	wrist_state = OFF_WRIST_ACTIVE;
	/* Changed reading: POLL_MS until the second reading agrees. */
	regs[SX932X_STAT0] = 0x00;
	CHECK(poll(1000) == 1);
	CHECK(wear_sx932x.next_ms() == POLL_MS);
	CHECK(poll(1000) == 0);
	CHECK(wear_sx932x.next_ms() == ASLEEP_MS);
	/* Lent or off: no wake deadline. */
	lent = true;
	CHECK(wear_sx932x.next_ms() == UINT32_MAX);
	lent = false;
	/* Failed read: schedules the retry backoff. */
	fail = true;
	CHECK(poll(1000) == -1);
	CHECK(!ready && wear_sx932x.next_ms() == RETRY_MS);
	fail = false;
	CHECK(poll(RETRY_MS) == -1);
	CHECK(resets == 11 && ready);
	CHECK(poll(1000) == -1);

	/* A chip of another ID is left alone for good. */
	ready = tried = false;
	regs[SX932X_WHOAMI] = 0x00;
	CHECK(poll(1000) == -1);
	CHECK(absent && resets == 11);
	before = transfers;
	CHECK(poll(100000) == -1);
	wear_sx932x.enable(false);
	CHECK(transfers == before);

	printf(failures ? "sx932x_test: %d failures\n" : "sx932x_test: ok\n", failures);
	return failures != 0;
}
