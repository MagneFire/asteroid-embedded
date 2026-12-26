#include <stdio.h>
#include "check.h"
#include "sensors/hub_ssp.c"

static const struct board fake = { .name = "fake",
				   .hub_pins = { .gpio = 1,
						 .cs = 5,
						 .reset = 6,
						 .up_int = 7,
						 .dn_int = 8,
						 .dn_ack = 9,
						 .ldo = 24,
						 .ldo_uv = 3300000 } };
const struct board *board = &fake;

static uint64_t us;
static unsigned level[16];
static void (*edge_fn)(unsigned n);
static bool sched_armed, posted, supply = true;
static uint32_t sched_t;

static struct {
	/* quiet answers no payloads, zero answers with an empty head first. */
	bool dead, quiet, zero;
	uint8_t refuses;
	uint8_t header[SSP_HEADER], got[64];
	unsigned resets, adds, removes;
	uint32_t reset_at, gap_min;

	enum {
		R_HEADER,
		R_HEAD,
		R_DATA
	} next;

	uint8_t head[SSP_HEAD], data[8192];
	unsigned off;
	uint8_t log[512];
	unsigned log_n;
	uint8_t queue[64];
	unsigned queue_n;
} hub;

uint32_t time_us(void)
{
	return (uint32_t)(us += 5);
}

uint32_t time_ms(void)
{
	return (uint32_t)((us += 5) / 1000);
}

void delay_us(uint32_t n)
{
	us += n;
}

static void ask(uint16_t options, const uint8_t *p, unsigned n)
{
	hub.head[0] = (uint8_t)options;
	hub.head[1] = 0;
	hub.head[2] = (uint8_t)n;
	hub.head[3] = (uint8_t)(n >> 8);
	if (p)
		memcpy(hub.data, p, n);
	hub.off = 0;
	hub.next = R_HEAD;
	level[7] = 0;
	edge_fn(7);
}

unsigned gpio_get(unsigned n)
{
	return level[n];
}

void gpio_set(unsigned n, unsigned v)
{
	if (n == 6 && v && !level[6]) {
		if (hub.resets && time_ms() - hub.reset_at < hub.gap_min)
			hub.gap_min = time_ms() - hub.reset_at;
		hub.resets++;
		hub.reset_at = time_ms();
		hub.next = R_HEADER;
		level[7] = level[9] = 1;
	}
	if (n == 8 && !hub.dead)
		level[9] = v;
	bool asked = n == 8 && v && !level[8] && hub.header[0] && !hub.dead && !hub.quiet;
	level[n] = v;
	if (!asked)
		return;
	unsigned len = hub.header[1];
	uint8_t reply[4] = { 0 };
	uint8_t cmd = hub.header[0];
	hub.header[0] = 0;
	if (!len || cmd == hub.refuses)
		return;
	if (hub.zero) {
		static uint8_t none[SSP_HEAD];
		hub.zero = false;
		memcpy(hub.head, none, sizeof none);
		hub.next = R_HEAD;
		edge_fn(7);
		return;
	}
	if (cmd == SSP_WHOAMI)
		reply[0] = SSP_DEVICE_ID;
	if (cmd == SSP_SENSOR_SCANNING) {
		reply[0] = 3;
		reply[2] = 0x1c;
	}
	ask(hub.header[3], reply, len > 4 ? 0 : len);
	hub.head[2] = (uint8_t)len;
}

int spi_init(unsigned port, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t hz)
{
	CHECK(pins[0] == 4 && pins[1] == 3 && pins[2] == 1 && mode == 1 && hz == 5000000);
	return 0;
}

int spi_xfer(unsigned port, const uint8_t *tx, uint8_t *rx, unsigned n)
{
	CHECK(!level[5]);
	switch (hub.next) {
	case R_HEADER:
		CHECK(tx && n == SSP_HEADER && !level[8] && !level[9]);
		if (!tx)
			return -1;
		memcpy(hub.header, tx, SSP_HEADER);
		if (hub.log_n < sizeof hub.log)
			hub.log[hub.log_n++] = tx[0];
		hub.adds += tx[0] == SSP_SENSOR_ADD;
		hub.removes += tx[0] == SSP_SENSOR_REMOVE;
		break;
	case R_HEAD:
		CHECK(!tx && n == SSP_HEAD);
		memcpy(rx, hub.head, SSP_HEAD);
		level[7] = 1;
		hub.next = hub.head[2] | hub.head[3] ? R_DATA : R_HEADER;
		break;
	case R_DATA: {
		unsigned len = hub.head[2] | (unsigned)hub.head[3] << 8;
		CHECK(hub.off + n <= len);
		if (tx)
			memcpy(hub.got, tx, n);
		else if (rx)
			memcpy(rx, hub.data + hub.off, n);
		hub.off += n;
		if (hub.off >= len)
			hub.next = R_HEADER;
		if (hub.off >= len && hub.queue_n) {
			unsigned queued = hub.queue_n;
			hub.queue_n = 0;
			ask(SSP_HUB_WRITE, hub.queue, queued);
		}
		break;
	}
	}
	return 0;
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	edge_fn = fn;
}

void gpio_irq_enable(unsigned n, bool on)
{
}

void wake_pin(unsigned pin, bool on, bool high)
{
}

int regulator_on(uint32_t id, uint32_t uv)
{
	supply = true;
	return 0;
}

int regulator_off(uint32_t id)
{
	supply = false;
	return 0;
}

int storage_read_file(const char *part, const char *path, void *buf, uint32_t len)
{
	return -1;
}

bool sched_add(struct sched_task *t)
{
	return true;
}

void sched_post(const struct sched_task *t)
{
	posted = true;
}

void sched_after(struct sched_task *t, uint32_t now, uint32_t ms)
{
	sched_armed = true;
	sched_t = now + ms;
}

void sched_cancel(struct sched_task *t)
{
	sched_armed = false;
}

void sched_unpost(const struct sched_task *unposted)
{
	posted = false;
}

static void run(uint32_t ms)
{
	for (uint32_t end = time_ms() + ms; (int32_t)(end - time_ms()) > 0;) {
		if (posted || (sched_armed && (int32_t)(time_ms() - sched_t) >= 0)) {
			posted = sched_armed = false;
			if (task.run(time_ms()))
				posted = true;
		}
		us += 500;
	}
}

static bool told_in_order(const uint8_t *want, unsigned n)
{
	if (hub.log_n != n || memcmp(hub.log, want, n)) {
		for (unsigned i = 0; i < hub.log_n; i++)
			printf("%02x ", hub.log[i]);
		printf("\n");
		return false;
	}
	return true;
}

static unsigned put_accel(uint8_t *p, int x, int y, int z, uint32_t t)
{
	const int v[3] = { x, y, z };
	p[0] = SSP_INST_BYPASS;
	p[1] = SSP_ACCEL;
	for (int k = 0; k < 3; k++) {
		int raw = v[k] * 4096 / 1000;
		p[2 + 2 * k] = (uint8_t)raw;
		p[3 + 2 * k] = (uint8_t)(raw >> 8);
	}
	for (int k = 0; k < 4; k++)
		p[8 + k] = (uint8_t)(t >> (8 * k));
	return 12;
}

static void send_frame(const uint8_t *p, unsigned n)
{
	ask(SSP_HUB_WRITE, p, n);
	run(20);
}

static void setup_runs(void)
{
	static const uint8_t boot[] = { SSP_INST_RESET };
	static const uint8_t want[] = { 0x0f, 0xf1, 0xfd, 0xf4, 0xf0, 0xdc,
					0xcd, 0xce, 0xdb, 0xd1, 0xa1, 0xd3 };
	hub.gap_min = UINT32_MAX;
	level[7] = level[9] = level[8] = 1;
	CHECK(hub_ssp.init() && !supply);
	CHECK(!hub_ssp.can_power_collapse());
	run(190);
	CHECK(hub.resets == 0);
	run(50);
	CHECK(hub.resets == 1);
	send_frame(boot, sizeof boot);
	run(2000);
	CHECK(hub_state == H_READY && hub_ssp.can_power_collapse());
	CHECK(told_in_order(want, sizeof want));
	/* The last payload: the accelerometer at 40 ms, held for 1 s. */
	static const uint8_t accel[] = { 0, 40, 0, 0, 0, 0xe8, 3, 0, 0, 2, 0 };
	CHECK(!memcmp(hub.got, accel, sizeof accel));
	CHECK(!sched_armed);
}

static void tell_asleep(bool asleep)
{
	struct device_state now = { .awake = !asleep, .screen = DEVICE_SCREEN_ON },
			    was = { .awake = asleep, .screen = DEVICE_SCREEN_ON };
	hub_ssp.device_changed(now, was);
}

static void sleeps_and_wakes(void)
{
	static const uint8_t down[] = { 0xd2, 0xa4 }, up[] = { 0xd1, 0xa4 };
	static const uint8_t held[] = { 0, 80, 0, 0, 0, 0x10, 0x27, 0, 0, 2, 0 };
	hub.log_n = 0;
	tell_asleep(true);
	run(100);
	CHECK(told_in_order(down, sizeof down) && !memcmp(hub.got, held, sizeof held));
	CHECK(hub_ssp.can_power_collapse() && !sched_armed);
	hub.log_n = 0;
	tell_asleep(false);
	run(100);
	CHECK(told_in_order(up, sizeof up));

	static const uint8_t suspend[] = { 0xd2, 0xa4, 0xd4 }, resume[] = { 0xd3, 0xd1, 0xa4 };
	CHECK(!hub_ssp.option("mask", 1));
	hub.log_n = 0;
	tell_asleep(true);
	run(100);
	CHECK(told_in_order(suspend, sizeof suspend));
	hub.log_n = 0;
	tell_asleep(false);
	run(100);
	CHECK(told_in_order(resume, sizeof resume));
	hub_ssp.option("mask", 0);
	run(100);
}

static void counts_steps(void)
{
	static uint32_t t = 5000;
	uint32_t before = hub_ssp.steps();
	for (unsigned f = 0; f < 38; f++) {
		uint8_t p[120];
		unsigned n = 0;
		for (unsigned i = 0; i < 10; i++, t += 40)
			n += put_accel(p + n, 0, 0, t % 480 < 240 ? 1300 : 700, t);
		send_frame(p, n);
	}
	uint32_t steps = hub_ssp.steps() - before;
	CHECKF(steps >= 28 && steps <= 33, "%u steps", steps);
	CHECK(count.gaps == 0);
	int16_t v[3];
	CHECK(!hub_ssp.accel(v));
}

static void counts_steps_asleep(void)
{
	static uint32_t hub_ms = 30000;
	tell_asleep(true);
	run(100);
	CHECK(told.accel.delay_ms == ACCEL_ASLEEP_MS && told.accel.latency_ms == STEPS_ASLEEP_MS);
	uint32_t before = hub_ssp.steps(), gaps = count.gaps;
	for (unsigned frame_index = 0; frame_index < 19; frame_index++) {
		uint8_t frame_bytes[120];
		unsigned len = 0;
		for (unsigned i = 0; i < 10; i++, hub_ms += 76 + (frame_index * 10 + i) * 7 % 13)
			len += put_accel(frame_bytes + len, 0, 0, hub_ms % 480 < 240 ? 1300 : 700,
					 hub_ms);
		send_frame(frame_bytes, len);
	}
	uint32_t steps = hub_ssp.steps() - before;
	CHECKF(steps >= 28 && steps <= 33, "%u steps at 80 ms", steps);
	CHECK(count.gaps == gaps + 1);

	CHECK(!hub_ssp.option("steps_wm", FRAME_MAX));
	run(100);
	CHECK(told.accel.latency_ms == ACCEL_HOLD_MAX * ACCEL_ASLEEP_MS);
	CHECK(!hub_ssp.option("steps_wm", 100 * SAMPLE_BYTES));
	run(100);
	CHECK(told.accel.latency_ms == 100 * ACCEL_ASLEEP_MS);
	hub_ssp.option("steps_wm", STEPS_ASLEEP_MS / ACCEL_ASLEEP_MS * SAMPLE_BYTES);

	hub_ssp.option("smd", 0);
	hub_ssp.tilt_on(true);
	run(100);
	CHECK(told.accel.delay_ms == ACCEL_MS && told.accel.latency_ms == RAISE_MS);
	hub_ssp.tilt_on(false);
	hub_ssp.option("smd", 1);
	hub_ssp.accel_on(true);
	run(100);
	CHECK(told.accel.delay_ms == ACCEL_MS && !told.accel.latency_ms);
	hub_ssp.accel_on(false);
	tell_asleep(false);
	run(100);
	CHECK(told.accel.delay_ms == ACCEL_MS && told.accel.latency_ms == STEPS_AWAKE_MS);
}

static void second_edge(void)
{
	/* The next frame's edge comes while the first is read. */
	uint8_t first[24];
	put_accel(first, 0, 0, 1000, 0);
	put_accel(first + 12, 0, 0, 1000, 40);
	put_accel(hub.queue, 0, 0, 1000, 80);
	hub.queue_n = 12;
	uint32_t frames = count.frames, samples = count.samples;
	ask(SSP_HUB_WRITE, first, sizeof first);
	CHECK(posted);
	posted = false;
	CHECK(!task.run(time_ms()));
	CHECK(count.frames - frames == 2 && count.samples - samples == 3);
	CHECK(!posted && served == edges && hub_ssp.can_power_collapse());
}

static void counts_odd_frames(void)
{
	uint32_t before = hub_ssp.steps(), t = 0, gaps = count.gaps;
	static uint8_t p[500 * 12];
	unsigned n = 0;
	for (unsigned i = 0; i < 380; i++, t += 40) {
		n += put_accel(p + n, 0, 0, t % 480 < 240 ? 1300 : 700, i % 10 * 40);
		if (i % 10 == 9) {
			send_frame(p, n);
			n = 0;
		}
	}
	uint32_t steps = hub_ssp.steps() - before;
	CHECKF(steps >= 28 && steps <= 33, "%u steps with time starting over", steps);
	CHECK(count.gaps == gaps);

	before = hub_ssp.steps();
	uint32_t samples = count.samples;
	for (unsigned i = 0; i < 500; i++)
		n += put_accel(p + n, 0, 0, i * 40 % 480 < 240 ? 1300 : 700, i * 40);
	send_frame(p, n);
	steps = hub_ssp.steps() - before;
	CHECK(count.samples - samples == 500 && count.bad == 0);
	CHECKF(steps >= 38 && steps <= 43, "%u steps in a long frame", steps);
}

static void refuses_garbage(void)
{
	uint32_t bad = count.bad, samples = count.samples;
	static uint8_t p[3000];
	memset(p, 0x99, sizeof p);
	put_accel(p, 0, 0, 1000, 5);
	send_frame(p, sizeof p);
	CHECK(count.bad == bad + 1 && count.samples == samples + 1 && hub.next == R_HEADER);
	uint64_t t0 = us;
	ask(SSP_HUB_WRITE, NULL, 0xffff);
	step(time_ms());
	CHECK(count.bad == bad + 2 && us - t0 < 5000);
	hub.next = R_HEADER;

	uint32_t timeouts = count.timeouts;
	hub.zero = true;
	hub_ssp.accel_on(true);
	run(100);
	CHECK(count.bad == bad + 3 && told.accel.on && told.accel.latency_ms);
	run(3000);
	CHECK(count.timeouts == timeouts + 1 && !told.accel.latency_ms);
	hub_ssp.accel_on(false);
	run(100);
}

static void skips_debug_noise(void)
{
	static const uint8_t noise[] = { SSP_INST_DEBUG, 5, 'R', 'M', ' ', '0', 0 };
	static const uint8_t debug[] = { SSP_INST_DEBUG, 5, 'A', 'T', '-', 'S', 0 };
	unsigned before = debug_lines;
	send_frame(noise, sizeof noise);
	CHECK(debug_lines == before);
	send_frame(debug, sizeof debug);
	CHECK(debug_lines == before + 1);
}

static void picks_up(void)
{
	static const uint8_t up[] = { SSP_INST_LIBRARY, 4, 0, 1, 1, 8, 0 };
	static const uint8_t add[] = { 0xb1 }, again[] = { 0xb2, 0xb1 }, off[] = { 0xb2 };
	hub.log_n = 0;
	CHECK(hub_ssp.tilt_on(true));
	run(50);
	CHECK(told_in_order(add, 1) && !hub_ssp.tilted());
	hub.log_n = 0;
	send_frame(up, sizeof up);
	CHECK(hub_ssp.tilted() && !hub_ssp.tilted());
	run(50);
	CHECK(told_in_order(again, 2));

	static const uint8_t shared[] = { SSP_INST_LIBRARY, 7, 0, 1, 1, 12, 1, 1, 8, 0 };
	hub.log_n = 0;
	send_frame(shared, sizeof shared);
	CHECK(hub_ssp.tilted());
	run(50);
	CHECK(told_in_order(again, 2));
	hub.log_n = 0;
	hub_ssp.tilt_on(false);
	run(50);
	CHECK(told_in_order(off, 1));
	send_frame(up, sizeof up);
	CHECK(!hub_ssp.tilted());
}

static void pickup_refuses(void)
{
	static const uint8_t boot[] = { SSP_INST_RESET };
	hub.refuses = SSP_LIBRARY_ADD;
	hub_ssp.tilt_on(true);
	run(2000);
	CHECK(!raise_streams());
	run(4000);
	CHECK(raise_streams() && told.accel.latency_ms == RAISE_MS && hub.resets == 1);
	hub.refuses = 0;
	send_frame(boot, sizeof boot);
	run(1000);
	CHECK(told.pickup && !raise_streams());
	hub_ssp.tilt_on(false);
	run(100);
	hub.adds = hub.removes = 0;
}

static void heart_rate(void)
{
	uint8_t beat[] = { SSP_INST_BYPASS, SSP_HRM_LIB, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4 };
	unsigned readings;
	hub_ssp.heart_rate_on(true);
	run(10);
	CHECK(supply && hub.adds == 0);
	run(100);
	CHECK(hub.adds == 1 && hub.got[0] == SSP_HRM_LIB && hub.got[1] == 100);
	send_frame(beat, sizeof beat);
	CHECK(hub_ssp.heart_rate(NULL, &readings) == HUB_NONE && readings == 0);
	beat[2] = 66;
	send_frame(beat, sizeof beat);
	CHECK(hub_ssp.heart_rate(NULL, &readings) == 66 && readings == 1);
	hub_ssp.heart_rate_on(false);
	run(100);
	CHECK(!supply && hub.removes == 1);
	CHECK(hub_ssp.heart_rate(NULL, &readings) == HUB_NONE && readings == 0);
}

static void recovers(void)
{
	static const uint8_t boot[] = { SSP_INST_RESET };
	uint32_t steps = hub_ssp.steps();
	hub.adds = 0;
	send_frame(boot, sizeof boot);
	run(1000);
	CHECK(hub_state == H_READY && hub.adds == 1 && hub.resets == 1);
	CHECK(hub_ssp.steps() == steps);

	hub.quiet = true;
	hub_ssp.accel_on(true);
	run(4000);
	CHECK(hub.resets == 1);
	run(6000);
	CHECK(hub.resets == 2);
	hub.quiet = false;
	run(10000);
	CHECK(hub_state == H_READY && hub_ssp.can_power_collapse());
	hub_ssp.accel_on(false);
	run(100);

	hub.dead = true;
	hub_ssp.accel_on(true);
	run(600000);
	CHECKF(hub.resets == RESETS_MAX && hub_state == H_GAVE_UP, "%u resets", hub.resets);
	CHECKF(hub.gap_min >= RESET_GAP_MS, "pulses %u ms apart", hub.gap_min);
	CHECK(hub_ssp.can_power_collapse() && !sched_armed);
}

static void powers_off(void)
{
	static const uint8_t want[] = { SSP_SENSOR_ADD, SSP_AP_SHUTDOWN };
	hub_ssp.heart_rate_on(true);
	run(10);
	CHECK(supply);
	us += HR_POWER_MS * 1000;
	hub.log_n = 0;
	hub.quiet = true;
	step(time_ms());
	hub_ssp.accel_on(true);
	hub_ssp.power_off();
	CHECK(told_in_order(want, sizeof want) && !supply && level[8]);
	hub.quiet = false;
	hub_state = H_READY;
	m_state = M_IDLE;
	hub_ssp.heart_rate_on(false);
	hub_ssp.accel_on(false);
	run(100);
}

int main(void)
{
	setup_runs();
	sleeps_and_wakes();
	counts_steps();
	counts_steps_asleep();
	second_edge();
	counts_odd_frames();
	refuses_garbage();
	skips_debug_noise();
	picks_up();
	pickup_refuses();
	heart_rate();
	powers_off();
	recovers();
	if (failures)
		printf("hub_ssp_test: %d failures\n", failures);
	return failures != 0;
}
