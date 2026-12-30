#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "check.h"
#include "off_wrist.h"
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
static bool sched_armed, posted, supply = true, supply_fails;
static unsigned supply_tries, supply_logs;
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

	/* The step library: held is what its next report has. */
	bool mute;
	uint8_t cmd, start[4], read_now[3];
	uint32_t held;
	unsigned starts, stops;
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
	uint8_t cmd = hub.cmd = hub.header[0];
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

static unsigned put_steps(uint8_t *data, uint32_t steps, bool reply)
{
	unsigned head = reply ? 7 : 6;
	memset(data, 0, head + 33);
	data[0] = SSP_INST_LIBRARY;
	data[1] = (uint8_t)(head - 3 + 33);
	data[3] = 1;
	data[4] = reply ? 3 : 1;
	data[5] = SSP_LIB_STEPS;
	data[head - 1] = reply ? 1 : 3;
	data[head] = 0x80;
	data[head + 10] = (uint8_t)(steps >> 16);
	data[head + 11] = (uint8_t)(steps >> 8);
	data[head + 12] = (uint8_t)steps;
	return head + 33;
}

static void library_told(void)
{
	bool steps = hub.got[0] == SSP_LIB_STEPS;
	if (hub.cmd == SSP_LIBRARY_ADD && steps) {
		hub.starts++;
		memcpy(hub.start, hub.got, sizeof hub.start);
	} else if (hub.cmd == SSP_LIBRARY_REMOVE && steps) {
		hub.stops++;
	} else if (hub.cmd == SSP_LIBRARY_DATA) {
		memcpy(hub.read_now, hub.got, sizeof hub.read_now);
		if (hub.mute)
			return;
		hub.queue_n = put_steps(hub.queue, hub.held, true);
		hub.held = 0;
	}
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
		if (hub.off >= len && tx)
			library_told();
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

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
}

void log_printf(const char *fmt, ...)
{
	supply_logs += !!strstr(fmt, "supply not on");
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	supply_tries++;
	supply = true;
	return supply_fails ? -EIO : 0;
}

int regulator_disable(uint32_t regulator)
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
	static const uint8_t want[] = { 0x0f, 0xf1, 0xfd, 0xf4, 0xf0, 0xdc, 0xcd,
					0xce, 0xdb, 0xd1, 0xa1, 0xb1, 0xb8, 0xd3 };
	hub.gap_min = UINT32_MAX;
	hub.mute = true;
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
}

static void walk(unsigned steps)
{
	static uint32_t hub_ms = 100000;
	for (unsigned frame_index = 0; frame_index < steps * 480 / 400; frame_index++) {
		uint8_t data[120];
		unsigned len = 0;
		for (unsigned i = 0; i < 10; i++, hub_ms += 40)
			len += put_accel(data + len, 0, 0, hub_ms % 480 < 240 ? 1300 : 700, hub_ms);
		send_frame(data, len);
	}
}

static void library_by_default(void)
{
	/* Samples count until its first report, also when that has to be asked for again. */
	static const uint8_t again[] = { SSP_LIBRARY_DATA, SSP_SENSOR_REMOVE };
	CHECK(told.library && told.accel.on && !library.counts);
	walk(30);
	uint32_t ours = hub_ssp.get_steps();
	CHECKF(ours >= 27 && ours <= 32, "%u steps before the first report", ours);
	hub.mute = false;
	hub.held = 30;
	hub.log_n = 0;
	run(REPORT_MS);
	CHECK(told_in_order(again, sizeof again));
	CHECK(library.counts && !told.accel.on && hub_ssp.get_steps() == ours && !sched_armed);
	hub.held = 12;
	hub_ssp.flush_steps();
	run(100);
	CHECK(hub_ssp.get_steps() == ours + 12);

	static const uint8_t off[] = { SSP_LIBRARY_DATA, SSP_SENSOR_ADD, SSP_LIBRARY_REMOVE };
	hub.log_n = 0;
	hub_ssp.option("steps_library", 0);
	run(100);
	CHECK(told_in_order(off, sizeof off) && told.accel.on);
	CHECK(!library.counts && !sched_armed);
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
	/* At 40 ms, held for 1 s. */
	static const uint8_t awake[] = { 0, 40, 0, 0, 0, 0xe8, 3, 0, 0, 2, 0 };
	hub.log_n = 0;
	tell_asleep(true);
	run(100);
	CHECK(told_in_order(down, sizeof down) && !memcmp(hub.got, held, sizeof held));
	CHECK(hub_ssp.can_power_collapse() && !sched_armed);
	hub.log_n = 0;
	tell_asleep(false);
	run(100);
	CHECK(told_in_order(up, sizeof up) && !memcmp(hub.got, awake, sizeof awake));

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
	uint32_t before = hub_ssp.get_steps();
	for (unsigned f = 0; f < 38; f++) {
		uint8_t p[120];
		unsigned n = 0;
		for (unsigned i = 0; i < 10; i++, t += 40)
			n += put_accel(p + n, 0, 0, t % 480 < 240 ? 1300 : 700, t);
		send_frame(p, n);
	}
	uint32_t steps = hub_ssp.get_steps() - before;
	CHECKF(steps >= 28 && steps <= 33, "%u steps", steps);
	CHECK(count.gaps == 0);
	int16_t v[3];
	CHECK(!hub_ssp.take_accel(v));
}

static void counts_steps_asleep(void)
{
	static uint32_t hub_ms = 30000;
	tell_asleep(true);
	run(100);
	CHECK(told.accel.delay_ms == ACCEL_ASLEEP_MS && told.accel.latency_ms == STEPS_ASLEEP_MS);
	uint32_t before = hub_ssp.get_steps(), gaps = count.gaps;
	for (unsigned frame_index = 0; frame_index < 19; frame_index++) {
		uint8_t frame_bytes[120];
		unsigned len = 0;
		for (unsigned i = 0; i < 10; i++, hub_ms += 76 + (frame_index * 10 + i) * 7 % 13)
			len += put_accel(frame_bytes + len, 0, 0, hub_ms % 480 < 240 ? 1300 : 700,
					 hub_ms);
		send_frame(frame_bytes, len);
	}
	uint32_t steps = hub_ssp.get_steps() - before;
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
	hub_ssp.tilt_set_enabled(true);
	run(100);
	CHECK(told.accel.delay_ms == ACCEL_MS && told.accel.latency_ms == RAISE_MS);
	hub_ssp.tilt_set_enabled(false);
	hub_ssp.option("smd", 1);
	hub_ssp.accel_set_enabled(true);
	run(100);
	CHECK(told.accel.delay_ms == ACCEL_MS && !told.accel.latency_ms);
	hub_ssp.accel_set_enabled(false);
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
	uint32_t before = hub_ssp.get_steps(), time = 0, gaps = count.gaps;
	static uint8_t p[500 * 12];
	unsigned n = 0;
	for (unsigned i = 0; i < 380; i++, time += 40) {
		n += put_accel(p + n, 0, 0, time % 480 < 240 ? 1300 : 700, i % 10 * 40);
		if (i % 10 == 9) {
			send_frame(p, n);
			n = 0;
		}
	}
	uint32_t steps = hub_ssp.get_steps() - before;
	CHECKF(steps >= 28 && steps <= 33, "%u steps with time starting over", steps);
	CHECK(count.gaps == gaps);

	before = hub_ssp.get_steps();
	uint32_t samples = count.samples;
	for (unsigned i = 0; i < 500; i++)
		n += put_accel(p + n, 0, 0, i * 40 % 480 < 240 ? 1300 : 700, i * 40);
	send_frame(p, n);
	steps = hub_ssp.get_steps() - before;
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
	hub_ssp.accel_set_enabled(true);
	run(100);
	CHECK(count.bad == bad + 3 && told.accel.on && told.accel.latency_ms);
	run(3000);
	CHECK(count.timeouts == timeouts + 1 && !told.accel.latency_ms);
	hub_ssp.accel_set_enabled(false);
	run(100);
}

static void skips_debug_noise(void)
{
	static const uint8_t noise[] = { SSP_INST_DEBUG, 5, 'R', 'M', ' ', '0', 0 };
	static const uint8_t library_noise[] = { SSP_INST_DEBUG, 5, 'P', 'D', ':', ' ', 'R' };
	static const uint8_t step_noise[] = { SSP_INST_DEBUG, 6, 'S', 't', 'e', 'p', '=', '1' };
	static const uint8_t debug[] = { SSP_INST_DEBUG, 5, 'A', 'T', '-', 'S', 0 };
	unsigned before = debug_lines;
	send_frame(noise, sizeof noise);
	send_frame(library_noise, sizeof library_noise);
	send_frame(step_noise, sizeof step_noise);
	CHECK(debug_lines == before);
	send_frame(debug, sizeof debug);
	CHECK(debug_lines == before + 1);
}

static void picks_up(void)
{
	static const uint8_t up[] = { SSP_INST_LIBRARY, 4, 0, 1, 1, 8, 0 };
	static const uint8_t add[] = { 0xb1 }, again[] = { 0xb2, 0xb1 }, off[] = { 0xb2 };
	hub.log_n = 0;
	CHECK(hub_ssp.tilt_set_enabled(true));
	run(50);
	CHECK(told_in_order(add, 1) && !hub_ssp.take_tilt());
	hub.log_n = 0;
	send_frame(up, sizeof up);
	CHECK(hub_ssp.take_tilt() && !hub_ssp.take_tilt());
	run(50);
	CHECK(told_in_order(again, 2));

	static const uint8_t shared[] = { SSP_INST_LIBRARY, 7, 0, 1, 1, 12, 1, 1, 8, 0 };
	hub.log_n = 0;
	send_frame(shared, sizeof shared);
	CHECK(hub_ssp.take_tilt());
	run(50);
	CHECK(told_in_order(again, 2));
	hub.log_n = 0;
	hub_ssp.tilt_set_enabled(false);
	run(50);
	CHECK(told_in_order(off, 1));
	send_frame(up, sizeof up);
	CHECK(!hub_ssp.take_tilt());
}

static void picks_up_off_wrist(void)
{
	static const uint8_t up[] = { SSP_INST_LIBRARY, 4, 0, 1, 1, 8, 0 };
	static const uint8_t add[] = { SSP_LIBRARY_ADD }, off[] = { SSP_LIBRARY_REMOVE };
	struct device_state worn = { .screen = DEVICE_SCREEN_ON }, idle = worn, deep = worn;
	idle.wrist = OFF_WRIST_IDLE;
	deep.wrist = OFF_WRIST_DEEP;
	tell_asleep(true);
	run(50);
	hub.log_n = 0;
	hub_ssp.device_changed(idle, worn);
	run(50);
	hub_ssp.device_changed(deep, idle);
	run(50);
	CHECK(told_in_order(add, sizeof add) && hub.got[0] == SSP_LIB_MOTION);
	send_frame(up, sizeof up);
	CHECK(hub_ssp.take_tilt());
	run(50);
	hub.log_n = 0;
	hub_ssp.device_changed(worn, deep);
	run(50);
	CHECK(told_in_order(off, sizeof off));
	tell_asleep(false);
	run(50);
}

static void pickup_refuses(void)
{
	static const uint8_t boot[] = { SSP_INST_RESET };
	hub.refuses = SSP_LIBRARY_ADD;
	hub_ssp.tilt_set_enabled(true);
	run(2000);
	CHECK(!raise_streams());
	run(4000);
	CHECK(raise_streams() && told.accel.latency_ms == RAISE_MS && hub.resets == 1);
	hub.refuses = 0;
	send_frame(boot, sizeof boot);
	run(1000);
	CHECK(told.pickup && !raise_streams());
	hub_ssp.tilt_set_enabled(false);
	run(100);
	hub.adds = hub.removes = 0;
}

static void heart_rate(void)
{
	uint8_t beat[] = { SSP_INST_BYPASS, SSP_HRM_LIB, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4 };
	unsigned readings;
	hub_ssp.heart_rate_set_enabled(true);
	run(10);
	CHECK(supply && hub.adds == 0);
	run(100);
	CHECK(hub.adds == 1 && hub.got[0] == SSP_HRM_LIB && hub.got[1] == 100);
	send_frame(beat, sizeof beat);
	CHECK(hub_ssp.get_heart_rate(NULL, &readings) == HUB_NONE && readings == 0);
	beat[2] = 66;
	send_frame(beat, sizeof beat);
	CHECK(hub_ssp.get_heart_rate(NULL, &readings) == 66 && readings == 1);
	hub_ssp.heart_rate_set_enabled(false);
	run(100);
	CHECK(!supply && hub.removes == 1);
	CHECK(hub_ssp.get_heart_rate(NULL, &readings) == HUB_NONE && readings == 0);
}

static void heart_rate_unpowered(void)
{
	hub.adds = supply_tries = 0;
	supply_fails = true;
	hub_ssp.heart_rate_set_enabled(true);
	run(HR_RETRY_MS - 100);
	CHECK(supply_tries == 1 && !supply && !hr_powered && hub.adds == 0 && sched_armed);
	run(4 * HR_RETRY_MS);
	CHECKF(supply_tries == 5 && !supply && !hr_powered, "%u tries", supply_tries);
	CHECK(supply_logs == 1);
	supply_fails = false;
	run(HR_RETRY_MS + 100);
	CHECK(supply_tries == 6 && supply && hub.adds == 1 && told.heart_rate.on);
	hub_ssp.heart_rate_set_enabled(false);
	run(100);
	CHECK(!supply && !sched_armed);

	supply_fails = true;
	hub_ssp.heart_rate_set_enabled(true);
	run(100);
	hub_ssp.heart_rate_set_enabled(false);
	run(2 * HR_RETRY_MS);
	CHECK(supply_tries == 7 && !sched_armed);
	supply_fails = false;
}

/* The hub does not answer when told to start the sensor. */
static void heart_rate_refused(void)
{
	unsigned resets = hub.resets;
	hub.adds = supply_tries = 0;
	hub.refuses = SSP_SENSOR_ADD;
	hub_ssp.heart_rate_set_enabled(true);
	run(HR_RETRY_MS);
	CHECK(hub.adds == 1 && hr_refused && !supply && supply_tries == 1);
	hub.refuses = 0;
	run(HR_RETRY_MS);
	CHECK(hub.adds == 2 && told.heart_rate.on && !hr_refused && !hr_fails);
	CHECK(supply && supply_tries == 2);
	hub_ssp.heart_rate_set_enabled(false);
	run(100);

	hub.adds = supply_tries = 0;
	hub.refuses = SSP_SENSOR_ADD;
	hub_ssp.heart_rate_set_enabled(true);
	run(10 * HR_RETRY_MS);
	CHECKF(hub.adds == HR_FAILS && !sched_armed, "%u adds", hub.adds);
	CHECK(!supply && supply_tries == HR_FAILS);
	CHECK(hub.resets == resets && hub_state == H_READY);
	hub.refuses = 0;
	hub_ssp.heart_rate_set_enabled(false);
	run(100);
	CHECK(!supply && !told.heart_rate.on);
}

static void recovers(void)
{
	static const uint8_t boot[] = { SSP_INST_RESET };
	uint32_t steps = hub_ssp.get_steps();
	hub.adds = 0;
	send_frame(boot, sizeof boot);
	run(1000);
	CHECK(hub_state == H_READY && hub.adds == 1 && hub.resets == 1);
	CHECK(hub_ssp.get_steps() == steps);

	hub.quiet = true;
	hub_ssp.accel_set_enabled(true);
	run(4000);
	CHECK(hub.resets == 1);
	run(6000);
	CHECK(hub.resets == 2);
	hub.quiet = false;
	run(10000);
	CHECK(hub_state == H_READY && hub_ssp.can_power_collapse());
	hub_ssp.accel_set_enabled(false);
	run(100);

	/* Refused heart rate starts reset it at the fourth measurement, not at the fourth try. */
	unsigned resets = hub.resets;
	hub.refuses = SSP_SENSOR_ADD;
	for (unsigned i = 0; i < FAILS_MAX - 1; i++) {
		hub.adds = 0;
		hub_ssp.heart_rate_set_enabled(true);
		run(4 * HR_RETRY_MS);
		CHECKF(hub.adds == HR_FAILS && hub.resets == resets, "%u adds, %u resets", hub.adds,
		       hub.resets);
		hub_ssp.heart_rate_set_enabled(false);
		run(100);
	}
	hub_ssp.heart_rate_set_enabled(true);
	run(3000);
	CHECKF(hub.resets == resets + 1, "%u resets", hub.resets);
	hub.refuses = 0;
	hub_ssp.heart_rate_set_enabled(false);
	run(10000);
	CHECK(hub_state == H_READY);

	hub.dead = true;
	hub_ssp.accel_set_enabled(true);
	run(600000);
	CHECKF(hub.resets == RESETS_MAX && hub_state == H_GAVE_UP, "%u resets", hub.resets);
	CHECKF(hub.gap_min >= RESET_GAP_MS, "pulses %u ms apart", hub.gap_min);
	CHECK(hub_ssp.can_power_collapse() && !sched_armed);
}

static void library_starts(void)
{
	static const uint8_t start[] = { SSP_LIB_STEPS, 170, 60, 1 }, read_now[] = { 3, 1, 0 };
	static const uint8_t on[] = { SSP_LIBRARY_ADD, SSP_LIBRARY_DATA, SSP_SENSOR_REMOVE };
	uint32_t before = hub_ssp.get_steps();
	walk(30);
	uint32_t ours = hub_ssp.get_steps() - before;
	CHECKF(ours >= 27 && ours <= 32, "%u steps", ours);

	/* Our samples have the steps from before its first report. */
	before = hub_ssp.get_steps();
	hub.log_n = 0;
	hub.held = 9;
	CHECK(!hub_ssp.option("steps_library", 1));
	run(100);
	CHECK(told_in_order(on, sizeof on));
	CHECK(!memcmp(hub.start, start, sizeof start));
	CHECK(!memcmp(hub.read_now, read_now, sizeof read_now));
	CHECK(library.counts && !told.accel.on && hub_ssp.get_steps() == before);
	CHECK(!hub_ssp.is_holding_steps() && hub_ssp.can_power_collapse() && !sched_armed);
}

static uint32_t report(const uint8_t *data, unsigned len)
{
	uint8_t event[600] = { SSP_INST_LIBRARY, (uint8_t)len, (uint8_t)(len >> 8) };
	uint32_t before = hub_ssp.get_steps();
	memcpy(event + 3, data, len);
	send_frame(event, len + 3);
	return hub_ssp.get_steps() - before;
}

static void library_reports(void)
{
	static const uint8_t short_one[3 + 15] = { 1, 1, 3, 2, [7] = 9 };
	static const uint8_t short_two[3 + 15] = { 1, 1, 3, 0x42, [7] = 8 };
	static const uint8_t short_reply[4 + 15] = { 1, 3, 3, 1, 2, [8] = 7 };
	static const uint8_t long_one[3 + 33] = { 1, 1, 3, 0x80, [15] = 45 };
	static const uint8_t slots[3 + 2 + 3 * 20] = { 1, 1,         3,        0xc0,
						       3, [24] = 20, [44] = 0, [64] = 11 };
	static const uint8_t full[3 + 2 + 20] = { 1, 1, 3, 0xc0, 21, [24] = 6 };
	run(400000);
	CHECK(report(short_one, sizeof short_one) == 9);
	CHECK(report(short_two, sizeof short_two) == 8);
	CHECK(report(short_reply, sizeof short_reply) == 7);
	CHECK(report(long_one, sizeof long_one) == 45);
	CHECK(report(slots, sizeof slots) == 31);
	CHECK(report(full, sizeof full) == 6);
	run(400000);
	uint8_t big[4 + 2 + 21 * 20] = { 1, 3, 3, 1, 0xc0, 21 };
	for (unsigned i = 0; i < 21; i++)
		big[6 + 20 * i + 19] = 50;
	big[6 + 18] = 1;
	CHECK(report(big, sizeof big) == 21 * 50 + 256);

	/* A pick-up and two reports in a frame. */
	uint8_t mixed[4 + sizeof short_one + sizeof slots + 4] = { 1, 1, 8, 0 };
	hub_ssp.tilt_set_enabled(true);
	run(50);
	memcpy(mixed + 4, short_one, sizeof short_one);
	memcpy(mixed + 4 + sizeof short_one, slots, sizeof slots);
	memcpy(mixed + sizeof mixed - 4, mixed, 4);
	uint32_t pickups = count.pickups;
	CHECK(report(mixed, sizeof mixed) == 40 && count.pickups == pickups + 2);
	hub_ssp.tilt_set_enabled(false);
	run(50);
}

static void library_garbage(void)
{
	static const uint8_t long_one[3 + 33] = { 1, 1, 3, 0x80, [15] = 45 };
	uint32_t before = hub_ssp.get_steps();
	for (unsigned len = 1; len < sizeof long_one; len++)
		CHECK(report(long_one, len) == 0);
	static const uint8_t huge[3 + 33] = { 1, 1, 3, 0x80, [13] = 0xff, 0xff, 0xff };
	CHECK(report(huge, sizeof huge) == 0 && count.reports_refused == 1);
	CHECK(report(huge, sizeof huge) == 0 && library.counts);

	/* An event longer than its frame, then a good one. */
	uint8_t cut[40];
	uint32_t bad = count.bad;
	put_steps(cut, 5, true);
	send_frame(cut, 30);
	CHECK(count.bad == bad + 1 && hub_ssp.get_steps() == before);
	send_frame(cut, put_steps(cut, 5, true));
	CHECK(hub_ssp.get_steps() == before + 5);
}

static void library_asked(void)
{
	static const uint8_t down[] = { SSP_AP_SLEEP }, now[] = { SSP_LIBRARY_DATA };
	static const uint8_t up[] = { SSP_AP_WAKEUP, SSP_LIBRARY_DATA };
	hub.log_n = 0;
	tell_asleep(true);
	run(20000);
	CHECK(told_in_order(down, sizeof down) && hub_ssp.is_holding_steps());
	CHECK(hub_ssp.can_power_collapse() && !sched_armed && !told.accel.on);

	uint32_t before = hub_ssp.get_steps();
	hub.held = 40;
	hub.log_n = 0;
	uint32_t late = hub_ssp.get_late_steps();
	hub_ssp.flush_steps();
	hub_ssp.flush_steps();
	run(50);
	CHECK(told_in_order(now, sizeof now) && hub_ssp.get_steps() == before + 40);
	CHECK(hub_ssp.get_late_steps() == late + 40);

	hub.held = 30;
	hub.log_n = 0;
	tell_asleep(false);
	run(50);
	CHECK(told_in_order(up, sizeof up) && hub_ssp.get_steps() == before + 70);
	CHECK(!hub_ssp.is_holding_steps() && hub_ssp.get_late_steps() == late + 70);

	/* An answer that got lost is asked for again. */
	run(20000);
	hub.mute = true;
	hub_ssp.flush_steps();
	run(1000);
	hub.mute = false;
	hub.held = 12;
	run(REPORT_MS);
	CHECK(library.counts && hub_ssp.get_steps() == before + 82);
	CHECK(hub_ssp.get_late_steps() == late + 70);
}

static void library_shares_accel(void)
{
	uint32_t before = hub_ssp.get_steps();
	tell_asleep(true);
	hub_ssp.accel_set_enabled(true);
	run(50);
	CHECK(told.accel.on && !told.accel.latency_ms);
	walk(30);
	CHECK(hub_ssp.get_steps() == before);
	hub_ssp.accel_set_enabled(false);
	run(50);
	CHECK(!told.accel.on);
	hub_ssp.option("smd", 0);
	hub_ssp.tilt_set_enabled(true);
	run(50);
	CHECK(told.accel.on && told.accel.latency_ms == RAISE_MS);
	hub_ssp.tilt_set_enabled(false);
	hub_ssp.option("smd", 1);
	run(50);
	CHECK(!told.accel.on);
	tell_asleep(false);
	run(50);
}

/* Steps taken and then none until the watch is taken to be off the wrist. */
static enum off_wrist_state sit(struct off_wrist *wrist, uint32_t ms, unsigned *asked)
{
	enum off_wrist_state state = wrist->state;
	for (uint32_t end = time_ms() + ms; (int32_t)(end - time_ms()) > 0;) {
		uint32_t now = time_ms();
		off_wrist_steps(wrist, hub_ssp.get_steps(), now);
		wrist->steps_held = hub_ssp.is_holding_steps();
		state = off_wrist_step(
			wrist,
			&(const struct off_wrist_input){ .enabled = true,
							 .idle_ms = OFF_WRIST_STILL_MS,
							 .deep_ms = OFF_WRIST_DEEP_MS },
			now);
		if (off_wrist_take_ask_steps(wrist)) {
			(*asked)++;
			hub_ssp.flush_steps();
		}
		run(100);
	}
	return state;
}

static void library_off_wrist(void)
{
	struct off_wrist wrist;
	unsigned asked = 0;
	tell_asleep(true);
	run(50);
	off_wrist_init(&wrist, time_ms());
	CHECK(sit(&wrist, 60000, &asked) == OFF_WRIST_ACTIVE && !asked);
	hub.held = 25;
	CHECK(sit(&wrist, OFF_WRIST_STILL_MS, &asked) == OFF_WRIST_ACTIVE && asked == 1);
	CHECK(sit(&wrist, OFF_WRIST_STILL_MS - 120000, &asked) == OFF_WRIST_ACTIVE);
	CHECK(asked == 1);
	CHECK(sit(&wrist, 120000, &asked) == OFF_WRIST_IDLE && asked == 2);
	tell_asleep(false);
	run(50);
}

static void library_hub_resets(void)
{
	static const uint8_t boot[] = { SSP_INST_RESET };
	uint32_t before = hub_ssp.get_steps();
	unsigned starts = hub.starts;
	hub.held = 0;
	hub.mute = true;
	send_frame(boot, sizeof boot);
	CHECK(!library.counts && hub_ssp.get_steps() == before);
	run(1000);
	CHECK(hub.starts == starts + 1 && told.accel.on && !library.counts);
	walk(30);
	uint32_t ours = hub_ssp.get_steps() - before;
	CHECKF(ours >= 27 && ours <= 32, "%u steps after a reset", ours);
	hub.mute = false;
	hub.held = 30;
	send_frame(boot, sizeof boot);
	run(1000);
	CHECK(library.counts && !told.accel.on && hub_ssp.get_steps() == before + ours);

	/* One that starts the hub over each time is given up. */
	hub.mute = true;
	for (unsigned i = 0; i < 4; i++) {
		send_frame(boot, sizeof boot);
		run(1000);
	}
	CHECK(library.refused && told.accel.on && !told.library);
	hub.mute = false;
	hub_ssp.option("steps_library", 1);
	run(100);
	CHECK(library.counts);
}

static void library_stops(void)
{
	static const uint8_t off[] = { SSP_LIBRARY_DATA, SSP_SENSOR_ADD, SSP_LIBRARY_REMOVE };
	run(20000);
	uint32_t before = hub_ssp.get_steps();
	hub.held = 22;
	hub.log_n = 0;
	hub_ssp.option("steps_library", 0);
	run(100);
	CHECK(told_in_order(off, sizeof off));
	CHECK(hub_ssp.get_steps() == before + 22 && !library.counts && told.accel.on);
	uint8_t late_report[40];
	send_frame(late_report, put_steps(late_report, 5, false));
	CHECK(hub_ssp.get_steps() == before + 22);

	/* Back and forth: only what the library held is added, once. */
	for (unsigned i = 0; i < 6; i++) {
		hub.held = 10;
		hub_ssp.option("steps_library", i % 2 == 0);
		run(i % 3 ? 100 : 3);
	}
	run(20000);
	CHECK(!library.counts && !told.library && told.accel.on);
	uint32_t added = hub_ssp.get_steps() - before - 22;
	CHECKF(added <= 30 && added % 10 == 0, "%u steps added", added);
}

static void library_silent(void)
{
	unsigned stops = hub.stops, starts = hub.starts;
	uint32_t before = hub_ssp.get_steps();
	hub.mute = true;
	hub_ssp.option("steps_library", 1);
	run(100);
	CHECK(told.library && told.accel.on && !library.counts);
	walk(30);
	uint32_t ours = hub_ssp.get_steps() - before;
	CHECKF(ours >= 27 && ours <= 32, "%u steps while asked", ours);
	run(REPORT_MS);
	CHECK(!library.refused && told.accel.on);
	run(2 * REPORT_MS);
	CHECK(library.refused && !told.library && told.accel.on && hub.stops == stops + 1);
	run(60000);
	CHECK(hub.starts == starts + 1 && !sched_armed && hub.resets == 1);

	/* Not taken at all. */
	hub.refuses = SSP_LIBRARY_ADD;
	hub_ssp.option("steps_library", 1);
	run(20000);
	CHECK(library.refused && told.accel.on && hub.resets == 1);
	hub.refuses = 0;

	/* Its first request is not taken. */
	hub.mute = false;
	hub.refuses = SSP_LIBRARY_DATA;
	hub_ssp.option("steps_library", 1);
	run(20000);
	CHECK(library.refused && told.accel.on && !told.library && hub.resets == 1);
	hub.refuses = 0;

	/* Silent after it has counted. */
	hub.mute = false;
	hub_ssp.option("steps_library", 1);
	run(100);
	CHECK(library.counts);
	hub.mute = true;
	hub_ssp.flush_steps();
	run(2 * REPORT_MS);
	CHECK(library.counts);
	run(2 * REPORT_MS);
	CHECK(library.refused && told.accel.on && !told.library);
	hub.mute = false;
	hub_ssp.option("steps_library", 1);
	run(20000);
	CHECK(library.counts);
}

static void library_powers_off(void)
{
	uint32_t before = hub_ssp.get_steps();
	hub.held = 15;
	hub.log_n = 0;
	hub_ssp.power_off();
	static const uint8_t want[] = { SSP_LIBRARY_DATA, SSP_AP_SHUTDOWN };
	CHECK(told_in_order(want, sizeof want) && hub_ssp.get_steps() == before + 15);

	/* No answer doesn't hold up the reboot. */
	hub_state = H_READY;
	m_state = M_IDLE;
	run(100);
	hub.mute = true;
	uint32_t start = time_ms();
	hub_ssp.power_off();
	CHECK(time_ms() - start < REPORT_OFF_MS + 200);
	hub.mute = false;
	hub_state = H_READY;
	m_state = M_IDLE;
	hub_ssp.option("steps_library", 0);
	run(20000);
	CHECK(!told.library && told.accel.on);
}

static void powers_off(void)
{
	static const uint8_t want[] = { SSP_SENSOR_ADD, SSP_AP_SHUTDOWN };
	hub_ssp.heart_rate_set_enabled(true);
	run(10);
	CHECK(supply);
	us += HR_POWER_MS * 1000;
	hub.log_n = 0;
	hub.quiet = true;
	step(time_ms());
	hub_ssp.accel_set_enabled(true);
	hub_ssp.power_off();
	CHECK(told_in_order(want, sizeof want) && !supply && level[8]);
	hub.quiet = false;
	hub_state = H_READY;
	m_state = M_IDLE;
	hub_ssp.heart_rate_set_enabled(false);
	hub_ssp.accel_set_enabled(false);
	run(100);
}

int main(void)
{
	setup_runs();
	library_by_default();
	sleeps_and_wakes();
	counts_steps();
	counts_steps_asleep();
	second_edge();
	counts_odd_frames();
	refuses_garbage();
	skips_debug_noise();
	picks_up();
	picks_up_off_wrist();
	pickup_refuses();
	heart_rate();
	heart_rate_unpowered();
	heart_rate_refused();
	library_starts();
	library_reports();
	library_garbage();
	library_asked();
	library_shares_accel();
	library_off_wrist();
	library_hub_resets();
	library_stops();
	library_silent();
	library_powers_off();
	powers_off();
	recovers();
	if (failures)
		printf("hub_ssp_test: %d failures\n", failures);
	return failures != 0;
}
