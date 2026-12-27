/* narwhal's steps against a fake ICM-40604 on the host: a motion starts a
 * walk, the FIFO's samples are counted at its watermark, a still watch
 * ends it and wake on motion comes back, with the tilt on or off, or
 * significant motion instead with the tilt off; a
 * packet the FIFO was not set up for empties it, and a watermark that
 * never comes still gets the steps. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "sched.h"
#include "sensors/hub.h"
#include "sensors/ak09918.h"
#include "sensors/bmp280.h"
#include "sensors/compass.h"
#include "sensors/fusion.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board fake_board = {
	.hub = &hub_icm40604,
	.hub_pins = { .spi = 3, .gpio = 0, .func = 1, .cs = 2, .irq = 96, .mpm = 36 },
};
const struct board *board = &fake_board;

static uint32_t now_ms;

uint32_t time_ms(void)
{
	return now_ms;
}

void delay_ms(uint32_t ms)
{
	now_ms += ms;
}

void delay_us(uint32_t us)
{
}

void log_printf(const char *fmt, ...)
{
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
}

void gpio_set(unsigned n, unsigned v)
{
}

static bool int1, irq_on, wake_on;
static void (*handler)(unsigned pin);

unsigned gpio_get(unsigned n)
{
	return int1;
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned pin))
{
	handler = fn;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	irq_on = enabled;
}

void gpio_irq_ack(unsigned n)
{
}

void wake_pin(unsigned pin, bool on, bool high)
{
	wake_on = on;
}

int spi_init(unsigned qup, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t hz)
{
	return 0;
}

bool sched_add(struct sched_task *t)
{
	return true;
}

void sched_after(struct sched_task *t, uint32_t now, uint32_t ms)
{
}

void sched_cancel(struct sched_task *t)
{
}

bool ak09918_set_period(uint32_t period_ms)
{
	return true;
}

int ak09918_read(int16_t v[3])
{
	return AK09918_NONE;
}

void ak09918_status(say_fn say)
{
}

bool bmp280_start(void)
{
	return false;
}

bool bmp280_read(int32_t *p)
{
	return false;
}

void bmp280_status(say_fn say)
{
}

void compass_init(struct compass *c)
{
}

void compass_restart(struct compass *c)
{
}

int compass_feed(struct compass *c, const float raw[3], const float gyro[3], float dt, float out[3])
{
	return -1;
}

int compass_overflow(struct compass *c)
{
	return -1;
}

unsigned compass_bins(const struct compass *c)
{
	return 0;
}

void fusion_init(struct fusion *f)
{
}

void fusion_update(struct fusion *f, const float a[3], const float w[3], const float m[3], int acc,
		   float dt)
{
}

bool fusion_angles(const struct fusion *f, float out[3])
{
	return false;
}

/* The chip: its registers, a FIFO of 8-byte packets at 25 Hz that stops
 * when full, and wake on motion and the FIFO's watermark latched on INT1. */
static uint8_t regs[128], fifo[1032];
static unsigned fifo_n, fifo_at, flushes, count_reads;
static int16_t now_v[3], wom_v[3];
static bool walking, bad_next, no_watermark, jolt_next, jolt_in_drain;
static int fail_reg = -1;
static uint32_t smd_from;
static bool smd_armed;

static void raise_int1(void)
{
	int1 = true;
	if (irq_on && handler)
		handler(96);
}

static uint32_t tick_ms;

static void counts(const double mg[3], int16_t chip[3])
{
	/* Device x is chip y, y chip x, z minus chip z. */
	chip[0] = (int16_t)lround(mg[1] * 16.384);
	chip[1] = (int16_t)lround(mg[0] * 16.384);
	chip[2] = (int16_t)lround(-mg[2] * 16.384);
}

/* A walk at 2 steps a second, or still face up. */
static void motion(double t, double mg[3])
{
	mg[0] = walking ? 250 * sin(2 * M_PI * 1.0 * t) : 0;
	mg[1] = walking ? 150 * sin(2 * M_PI * 1.0 * t + 1) : 0;
	mg[2] = 1000 + (walking ? 400 * sin(2 * M_PI * 2.0 * t) : 0);
}

static void tick(void)
{
	double mg[3];
	motion(now_ms / 1000.0, mg);
	if (jolt_next)
		mg[0] += 600;
	jolt_next = false;
	counts(mg, now_v);
	for (int i = 0; i < 3; i++) {
		regs[0x1f + 2 * i] = (uint8_t)(now_v[i] >> 8);
		regs[0x20 + 2 * i] = (uint8_t)now_v[i];
	}
	if (regs[0x16] == 0x80 && (regs[0x5f] & 1) && fifo_n + 8 <= sizeof fifo) {
		uint8_t *p = fifo + fifo_n;
		p[0] = bad_next ? 0x60 : 0x40;
		bad_next = false;
		for (int i = 0; i < 3; i++) {
			p[1 + 2 * i] = (uint8_t)(now_v[i] >> 8);
			p[2 + 2 * i] = (uint8_t)now_v[i];
		}
		p[7] = 25;
		fifo_n += 8;
	}
	unsigned wm = regs[0x60] | (regs[0x61] & 0x0f) << 8;
	if ((regs[0x5f] & 0x20) && (regs[0x65] & 4) && !no_watermark && fifo_n - fifo_at >= wm) {
		regs[0x2d] |= 4;
		raise_int1();
	}
	if ((regs[0x65] & 2) && !no_watermark && fifo_n + 8 > sizeof fifo) {
		regs[0x2d] |= 2;
		raise_int1();
	}
	/* Wake on motion against the sample before, its threshold in 1/256 g;
	 * significant motion when a second comes 1 s (short) or 3 s (long)
	 * after a first. Both latch whatever INT1 is routed to. */
	bool moved = false;
	int thr = regs[0x54] * 64;
	for (int i = 0; i < 3; i++)
		moved |= now_v[i] - wom_v[i] > thr || wom_v[i] - now_v[i] > thr;
	memcpy(wom_v, now_v, sizeof wom_v);
	if (regs[0x57] && moved) {
		regs[0x59] |= 1;
		unsigned mode = regs[0x57] & 3, gap = mode == 3 ? 3000 : 1000;
		if (mode >= 2 && (!smd_armed || now_ms - smd_from > gap + 2000)) {
			smd_from = now_ms;
			smd_armed = true;
		} else if (mode >= 2 && now_ms - smd_from >= gap) {
			regs[0x59] |= 8;
			smd_armed = false;
		}
		if (regs[0x59] & regs[0x66])
			raise_int1();
	}
}

int spi_xfer(unsigned qup, const uint8_t *tx, uint8_t *rx, unsigned n)
{
	uint8_t reg = tx[0] & 0x7f;
	if (!(tx[0] & 0x80)) {
		if (reg == fail_reg) {
			fail_reg = -1;
			return -5;
		}
		regs[reg] = tx[1];
		if (reg == 0x11)
			regs[0x2d] = 0x10;
		if (reg == 0x4b && (tx[1] & 2)) {
			fifo_n = fifo_at = 0;
			flushes++;
		}
		if ((reg == 0x16 && tx[1] == 0) || (reg == 0x5f && !tx[1]))
			fifo_n = fifo_at = 0;
		return 0;
	}
	for (unsigned i = 1; i < n; i++) {
		if (reg == 0x30) {
			if (jolt_in_drain && (regs[0x59] |= regs[0x66] & 1))
				jolt_in_drain = false;
			rx[i] = fifo_at < fifo_n ? fifo[fifo_at++] : 0x80;
			continue;
		}
		unsigned left = fifo_n - fifo_at;
		rx[i] = reg == 0x2e && i == 1 ? (uint8_t)(left >> 8) :
			reg == 0x2e && i == 2 ? (uint8_t)left :
			reg == 0x75           ? 0x32 :
						regs[reg + i - 1];
		if (reg == 0x2d || reg == 0x59) {
			regs[reg] = 0;
			int1 = false;
		}
	}
	count_reads += reg == 0x2e;
	if (reg == 0x30 && fifo_at == fifo_n)
		fifo_n = fifo_at = 0;
	return 0;
}

/* The main loop every 10 ms, the chip every 40. */
static void run(uint32_t ms)
{
	for (uint32_t end = now_ms + ms; now_ms < end; now_ms += 10) {
		if (now_ms - tick_ms >= 40) {
			tick_ms = now_ms;
			tick();
		}
		hub_icm40604.poll();
	}
}

int main(void)
{
	CHECK(hub_icm40604.init());
	CHECK(hub_icm40604.steps() == 0 && irq_on && wake_on);

	/* Tilt off, as with the screen on: wake on motion stays for steps,
	 * the walk turns it off and the FIFO takes over. */
	CHECK(hub_icm40604.tilt_set_enabled(false));
	CHECK(irq_on && regs[0x66] == 7);
	run(5000);
	walking = true;
	run(1000);
	CHECK(regs[0x16] == 0x80 && regs[0x5f] == 0x25 && regs[0x65] == 6 && regs[0x60] == 0xc0 &&
	      regs[0x61] == 3);
	CHECK(regs[0x66] == 0 && irq_on);
	count_reads = 0;
	run(59000);
	CHECK(hub_icm40604.steps() >= 100);
	/* A drain every 4.8 s. */
	CHECK(count_reads >= 11 && count_reads <= 13);

	/* Still: the last drain takes the walk's end, the walk ends and wake
	 * on motion is back. 120 steps in the minute, a few of them to start
	 * counting. */
	walking = false;
	run(25000);
	uint32_t steps = hub_icm40604.steps();
	CHECK(steps >= 110 && steps <= 125);
	CHECK(regs[0x16] == 0 && regs[0x5f] == 0 && regs[0x65] == 0 && regs[0x66] == 7 && irq_on);
	run(30000);
	CHECK(hub_icm40604.steps() == steps);

	/* Tilt on, as asleep: the same walk, wake on motion kept on. */
	CHECK(hub_icm40604.tilt_set_enabled(true));
	walking = true;
	run(60000);
	CHECK(regs[0x5f] == 0x25 && regs[0x66] == 7);
	CHECK(hub_icm40604.steps() - steps >= 100 && hub_icm40604.steps() - steps <= 125);

	/* A packet with the gyroscope in it: the FIFO is emptied, counting
	 * goes on. */
	steps = hub_icm40604.steps();
	bad_next = true;
	run(30000);
	CHECK(flushes == 1);
	CHECK(hub_icm40604.steps() - steps >= 45);

	/* No watermark interrupt: the timer drains, the FIFO having stopped
	 * full in between, and a larger watermark is taken at the next walk. */
	CHECK(hub_icm40604.option("steps_wm", 1000) == 0 &&
	      hub_icm40604.option("steps_wm", 2000) < 0);
	CHECK(regs[0x5f] == 0);
	no_watermark = true;
	steps = hub_icm40604.steps();
	run(65000);
	CHECK(regs[0x60] == 0xe8 && regs[0x61] == 3);
	CHECK(hub_icm40604.steps() - steps >= 30);
	no_watermark = false;

	/* The screen on during the look after a motion, mid-walk: the pin
	 * comes back for the FIFO and the tilt. */
	walking = true;
	run(20000);
	CHECK(regs[0x5f] == 0x25);
	for (unsigned i = 0; i < 200 && irq_on; i++)
		run(10);
	CHECK(!irq_on);
	CHECK(hub_icm40604.tilt_set_enabled(false));
	CHECK(irq_on);
	steps = hub_icm40604.steps();
	run(30000);
	CHECK(hub_icm40604.steps() - steps >= 50);
	CHECK(hub_icm40604.tilt_set_enabled(true));

	/* Significant motion with the tilt off: a jolt starts no walk, walking
	 * does, and plain wake on motion is back once it is off. */
	walking = false;
	run(25000);
	CHECK(regs[0x16] == 0);
	CHECK(hub_icm40604.tilt_set_enabled(false));
	CHECK(hub_icm40604.option("smd", 2) == 0);
	CHECK(regs[0x57] == 6 && regs[0x66] == 8 && irq_on);
	jolt_next = true;
	run(5000);
	CHECK(regs[0x16] == 0);
	walking = true;
	run(5000);
	CHECK(regs[0x16] == 0x80);
	walking = false;
	run(25000);
	CHECK(regs[0x16] == 0 && regs[0x66] == 8);
	CHECK(hub_icm40604.option("smd", 0) == 0);
	CHECK(regs[0x57] == 5 && regs[0x66] == 7);
	jolt_next = true;
	run(1000);
	CHECK(regs[0x16] == 0x80);
	run(25000);
	CHECK(hub_icm40604.tilt_set_enabled(true));

	/* A motion while the FIFO is read, the walk's last seconds standing
	 * still: the look for a tilt still starts. */
	walking = true;
	run(20000);
	walking = false;
	run(2000);
	CHECK(regs[0x16] == 0x80 && irq_on);
	jolt_in_drain = true;
	for (unsigned i = 0; i < 600 && jolt_in_drain; i++)
		run(10);
	run(10);
	CHECK(!jolt_in_drain && !irq_on);
	run(25000);

	/* A walk that cannot start leaves the FIFO off, and the next motion
	 * starts it. */
	CHECK(regs[0x16] == 0 && regs[0x5f] == 0);
	fail_reg = 0x65;
	jolt_next = true;
	run(100);
	CHECK(fail_reg < 0 && regs[0x5f] == 0 && regs[0x65] == 0);
	run(2000);
	jolt_next = true;
	run(100);
	CHECK(regs[0x5f] == 0x25 && regs[0x65] == 6);
	run(25000);

	/* Powered down: no walk, no counting. */
	hub_icm40604.power_down(true);
	steps = hub_icm40604.steps();
	CHECK(regs[0x5f] == 0);
	run(10000);
	CHECK(hub_icm40604.steps() == steps);

	printf(failures ? "icm40604_test: %d failures\n" : "icm40604_test: ok\n", failures);
	return failures != 0;
}
