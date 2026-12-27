/* The AP's driver for beluga's Apollo3 against a played MCU: its lines,
 * its IO slave's writes and reads, and its answers, decoded and built
 * with the MCU's own side of the protocol. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "companion/wire.h"
#include "companion/proto.h"
#include "sensors/hub.h"
#include "display/display.h"
#include "sched.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

#define CS     14
#define RESET  97
#define DN_INT 99
#define DN_ACK 92
#define UP_INT 28
#define UP_ACK 91
#define PINS   128

static const struct board test_board = {
	.hub = &hub_snshub,
	.light = &light_snshub,
	.hub_pins = { .spi = 4,
		      .gpio = 12,
		      .func = 1,
		      .cs = CS,
		      .reset = RESET,
		      .dn_int = DN_INT,
		      .dn_ack = DN_ACK,
		      .up_int = UP_INT,
		      .up_ack = UP_ACK,
		      .mpm = 17 },
};
const struct board *board = &test_board;

const char build_id[] = "snshubtest";

static unsigned captures, watches, unwatches, fault_checks;
static bool faulted;
static unsigned reply_ae;

bool mcu_save_blackbox(const char *why)
{
	CHECK(!strcmp(why, "hang"));
	captures++;
	return true;
}

void mcu_watch(void)
{
	watches++;
}

void mcu_unwatch(void)
{
	unwatches++;
}

static uint64_t now_us;
static unsigned levels[PINS], resets;
static void (*irq_fn[PINS])(unsigned);

/* The MCU: alive or not, a bad packet's dn_ack held, what it took, and
 * a packet staged for the AP with the reads and answers it saw. */
static bool alive, refuse_next;
static struct wire_rx mcu_rx;

static struct {
	uint16_t chan, id, len;
	uint8_t body[WIRE_PAYLOAD_MAX];
	uint8_t flags;
} got[256];

static unsigned got_n;
static uint8_t staged[WIRE_FRAME_MAX];
static unsigned staged_len, read_part, acks, naks;
static uint64_t ack_rise;
static uint16_t mcu_seq;
static bool mcu_resync = true;

uint32_t time_ms(void)
{
	return (uint32_t)(now_us / 1000);
}

/* Each read moves the clock, so a spin on it ends. */
uint32_t time_us(void)
{
	return (uint32_t)now_us++;
}

void delay_us(uint32_t us)
{
	now_us += us;
}

void delay_ms(uint32_t ms)
{
	now_us += (uint64_t)ms * 1000;
}

void wdt_feed(void)
{
}

static int up_int_wakes = -1;

void wake_pin(unsigned pin, bool on, bool high)
{
	CHECK(pin == 17 && high);
	up_int_wakes = on;
}

uint32_t rtc_read(void)
{
	return 1764763200;
}

bool rtc_valid(void)
{
	return true;
}

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

static struct sched_task *task;

bool sched_add(struct sched_task *t)
{
	task = t;
	return true;
}

void sched_post(const struct sched_task *t)
{
}

void sched_after(struct sched_task *t, uint32_t now, uint32_t ms)
{
}

void sched_cancel(struct sched_task *t)
{
}

int spi_init(unsigned qup, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t hz)
{
	CHECK(qup == 4 && pins[0] == 12 && pins[1] == 13 && pins[2] == 15 && func == 1 &&
	      mode == 0);
	return 0;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	irq_fn[n] = fn;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
}

void gpio_irq_ack(unsigned n)
{
}

unsigned gpio_get(unsigned n)
{
	return levels[n];
}

static void mcu_raise(unsigned pin)
{
	levels[pin] = 1;
	if (irq_fn[pin])
		irq_fn[pin](pin);
}

static void mcu_took(const struct wire_rx *r)
{
	struct wire_msg m;
	CHECK(wire_unwrap(r->buf + WIRE_HEADER, r->header.len, &m));
	if (got_n == sizeof got / sizeof got[0])
		return;
	got[got_n].chan = m.chan;
	got[got_n].id = m.id;
	got[got_n].len = m.len;
	got[got_n].flags = r->header.flags;
	memcpy(got[got_n].body, m.body, m.len);
	got_n++;
}

/* An answer within 19.5 ms takes the packet, a longer one asks again
 * after up_int dropped. dn_ack drops with dn_int after a refusal. */
void gpio_set(unsigned n, unsigned v)
{
	unsigned was = levels[n];
	levels[n] = v;
	if (n == RESET && v && !was)
		resets++;
	if (n == DN_INT && !v)
		levels[DN_ACK] = 0;
	if (n == DN_INT && v && !was && alive) {
		wire_rx_start(&mcu_rx);
		mcu_raise(DN_ACK);
	}
	if (n == UP_ACK && v && !was)
		ack_rise = now_us;
	if (n == UP_ACK && !v && was && levels[UP_INT]) {
		if (now_us - ack_rise < 19531) {
			acks++;
			levels[UP_INT] = 0;
			staged_len = 0;
			mcu_seq++;
			mcu_resync = false;
		} else {
			naks++;
			levels[UP_INT] = 0;
		}
	}
}

static void stage_reply(unsigned mode);

/* A faulted MCU resets itself once it has the ack, which drops up_int. */
bool mcu_fault_check(void)
{
	fault_checks++;
	if (!faulted)
		return false;
	faulted = false;
	levels[UP_INT] = 0;
	staged_len = 0;
	mcu_seq = 0;
	mcu_resync = true;
	return true;
}

/* The panel, as the Timepiece hands it over. */
static bool panel_on = true, panel_shown = true, panel_released;

bool display_showing(void)
{
	return panel_on;
}

void display_wake_hidden(void)
{
	panel_on = true;
}

void display_show(void)
{
	panel_shown = panel_on;
}

void display_release(void)
{
	panel_released = true;
}

static uint32_t battery = 57;

uint32_t batt_percent(void)
{
	return battery;
}

int spi_xfer(unsigned qup, const uint8_t *tx, uint8_t *rx, unsigned n)
{
	CHECK(qup == 4 && levels[CS] == 0);
	if (tx[0] == 0x80) {
		CHECK(n == 1 + WIRE_WRITE_PART + 1);
		enum wire_error err;
		enum wire_rx_state s = wire_rx_part(&mcu_rx, tx + 1, &err);
		if (s == WIRE_RX_DONE && !refuse_next) {
			mcu_took(&mcu_rx);
			levels[DN_ACK] = 0;
			if (got[got_n - 1].id == PROTO_POWER_OFF)
				stage_reply(PROTO_MODE_POWER_OFF);
		}
		if (s == WIRE_RX_DONE)
			refuse_next = false;
		return 0;
	}
	CHECK(tx[0] == 0x00 && n == 1 + WIRE_READ_SPAN);
	memset(rx, 0xee, n);
	unsigned off, direct, fifo;
	wire_read_slice(staged_len, read_part++, &off, &direct, &fifo);
	memcpy(rx + 1, staged + off, direct);
	memcpy(rx + 1 + WIRE_READ_FIFO_AT, staged + off + direct, fifo);
	return 0;
}

static void stage(const uint8_t *payload, unsigned len, bool resync)
{
	memcpy(staged + WIRE_HEADER, payload, len);
	wire_header_put(staged, mcu_seq, resync || mcu_resync ? WIRE_FLAG_RESYNC : 0,
			staged + WIRE_HEADER, len);
	staged_len = WIRE_HEADER + len;
	read_part = 0;
	mcu_raise(UP_INT);
}

static void stage_reply(unsigned mode)
{
	uint8_t body[32], env[48];
	struct proto_reply r = {
		mode, PROTO_MODE_NORMAL, PROTO_REBOOT_PIN, { 1764763200, 0 }, reply_ae
	};
	int n = proto_reply_put(body, sizeof body, &r);
	stage(env, wire_wrap(env, sizeof env, WIRE_CHAN_DATA, PROTO_REPLY, body, (unsigned)n),
	      false);
}

static void stage_events(const struct proto_sns_event *e, unsigned k)
{
	uint8_t body[PROTO_SNS_REPORT_MAX], env[WIRE_PAYLOAD_MAX];
	unsigned n = proto_sns_report(body, sizeof body, e, k);
	stage(env, wire_wrap_raw(env, sizeof env, WIRE_CHAN_SENSORS, body, n), false);
}

/* Polls for ms, as the main loop would; no poll may hold it long. */
static void run(uint32_t ms)
{
	uint64_t end = now_us + (uint64_t)ms * 1000;
	while (now_us < end) {
		uint64_t t0 = now_us;
		board->hub->poll();
		CHECK(now_us - t0 < 80000);
		now_us += 1000;
	}
}

static int find(uint16_t chan, uint16_t id, unsigned from)
{
	for (unsigned i = from; i < got_n; i++)
		if (got[i].chan == chan && got[i].id == id)
			return (int)i;
	return -1;
}

static int find_cmd(unsigned op, uint32_t handle, struct proto_sns_cmd *c, unsigned from)
{
	for (unsigned i = from; i < got_n; i++)
		if (got[i].chan == WIRE_CHAN_SENSORS && proto_sns_cmd(got[i].body, got[i].len, c) &&
		    c->op == op && c->handle == handle)
			return (int)i;
	return -1;
}

/* No MCU: the 373 is sent twice, then the MCU is reset; once it is up
 * its 377 gets 387, 386 and 384, and the step counter is turned on. */
static void hello_tests(void)
{
	CHECK(board->hub->init());
	/* up_int wakes the cluster through its MPM pin. */
	CHECK(up_int_wakes == 1);
	run(2900);
	CHECK(got_n == 0 && resets == 0 && levels[DN_INT] == 0);
	run(3200);
	CHECK(resets == 1 && captures == 1 && got_n == 0 && !watches);
	alive = true;
	run(1200);
	CHECK(got_n == 1 && got[0].chan == WIRE_CHAN_DATA && got[0].id == PROTO_NORMAL &&
	      (got[0].flags & WIRE_FLAG_RESYNC));
	unsigned mode;
	struct proto_time t;
	CHECK(proto_work_mode(got[0].body, got[0].len, &mode, &t) && mode == PROTO_MODE_NORMAL &&
	      t.time == 1764763200 && t.zone_min == 0);
	CHECK(levels[DN_INT] == 0 && levels[DN_ACK] == 0);
	/* Waiting for the answer. */
	CHECK(!board->hub->can_power_collapse());

	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	CHECK(acks == 1 && naks == 0 && !levels[UP_INT]);
	int ack = find(WIRE_CHAN_DATA, PROTO_BOOT_ACK, 1),
	    boot = find(WIRE_CHAN_DATA, PROTO_BOOT, 1), oobe = find(WIRE_CHAN_DATA, PROTO_OOBE, 1);
	CHECK(ack == 1 && boot == 2 && oobe == 3 && got[ack].len == 0);
	CHECK(!(got[ack].flags & WIRE_FLAG_RESYNC));
	CHECK(proto_boot(got[boot].body, got[boot].len, &t) && t.time == 1764763200);
	struct proto_sns_cmd c;
	int batch = find_cmd(PROTO_SNS_BATCH, PROTO_SNS_STEP_COUNTER, &c, 0);
	int act = find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_STEP_COUNTER, &c, 0);
	CHECK(batch > oobe && act == batch + 1 && c.enable);
}

static void sensor_tests(void)
{
	unsigned from = got_n;
	struct proto_sns_cmd c;
	board->hub->accel_set_enabled(true);
	board->hub->tilt_set_enabled(true);
	board->hub->heart_rate_set_enabled(true);
	board->hub->compass_set_enabled(true);
	board->light->keep(true);
	run(50);
	int b = find_cmd(PROTO_SNS_BATCH, PROTO_SNS_ACCEL, &c, from);
	CHECK(b >= 0 && c.period_ns == 100000000);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_ACCEL, &c, from) == b + 1 && c.enable);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_WRIST_TILT, &c, from) > 0 && c.enable);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_HEART_RATE, &c, from) > 0 && c.enable);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_LIGHT, &c, from) > 0 && c.enable);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_ORIENTATION, &c, from) > 0 && c.enable);
	/* Sensors that are on wake the AP with up_int, so only a packet
	 * on its way keeps it awake. */
	CHECK(board->hub->can_power_collapse());
	board->hub->tilt_set_enabled(false);
	CHECK(!board->hub->can_power_collapse());
	run(50);
	CHECK(board->hub->can_power_collapse());
	board->hub->tilt_set_enabled(true);
	run(50);

	int16_t v[3];
	float deg = 0;
	uint8_t status;
	unsigned readings;
	CHECK(!board->hub->accel(v) && board->light->finish() == -1 &&
	      board->hub->heading(&deg) == -1);
	struct proto_sns_event e[] = {
		{ PROTO_SNS_ACCEL,
		  1,
		  { proto_float_bits(0.0f), proto_float_bits(9.80665f),
		    proto_float_bits(-4.903325f), PROTO_SNS_HIGH } },
		{ PROTO_SNS_STEP_COUNTER, 2, { proto_float_bits(1234.0f) } },
		{ PROTO_SNS_WRIST_TILT, 3, { proto_float_bits(1.0f) } },
	};
	stage_events(e, 3);
	run(20);
	CHECK(board->hub->accel(v) && v[0] == 0 && v[1] >= 999 && v[1] <= 1000 && v[2] >= -500 &&
	      v[2] <= -499);
	CHECK(!board->hub->accel(v));
	CHECK(board->hub->steps() == 1234);
	CHECK(board->hub->tilted() && !board->hub->tilted());

	struct proto_sns_event f[] = {
		{ PROTO_SNS_HEART_RATE, 4, { proto_float_bits(72.0f), PROTO_SNS_HIGH } },
		{ PROTO_SNS_LIGHT, 5, { proto_float_bits(200.0f) } },
	};
	stage_events(f, 2);
	run(20);
	CHECK(board->hub->heart_rate(&status, &readings) == 72 && status == PROTO_SNS_HIGH &&
	      readings == 1);
	CHECK(board->light->finish() == 200);

	/* The MCU sends one again when it took our answer as an error. */
	unsigned before = acks;
	mcu_seq--;
	stage_events(f, 2);
	run(20);
	CHECK(acks == before + 1);
	board->hub->heart_rate(&status, &readings);
	CHECK(readings == 1);

	/* The accuracy is the status byte alone, whatever is above it. */
	struct proto_sns_event g[] = {
		{ PROTO_SNS_ORIENTATION, 6, { proto_float_bits(90.5f), 0, 0, 0x5a5a0002 } },
		{ PROTO_SNS_HEART_RATE, 7, { 0, (uint32_t)PROTO_SNS_NO_CONTACT } },
		{ PROTO_SNS_META, 8, { PROTO_SNS_ACCEL } },
	};
	stage_events(g, 3);
	run(20);
	CHECK(board->hub->heading(&deg) == 2 && deg == 90.5f);
	CHECK(board->hub->heart_rate(&status, NULL) == HUB_NONE);

	/* A bad sum is answered with a long pulse; the packet sent again
	 * is taken. */
	unsigned nak_before = naks, checks_before = fault_checks;
	struct proto_sns_event h[] = {
		{ PROTO_SNS_STEP_COUNTER, 9, { proto_float_bits(1300.0f) } }
	};
	stage_events(h, 1);
	staged[WIRE_HEADER + 6] ^= 0x40;
	run(60);
	CHECK(naks == nak_before + 1 && board->hub->steps() == 1234 &&
	      fault_checks == checks_before);
	stage_events(h, 1);
	run(20);
	CHECK(board->hub->steps() == 1300);

	/* A report over the direct bytes, with the FIFO's. */
	struct proto_sns_event many[PROTO_SNS_EVENTS];
	for (unsigned i = 0; i < PROTO_SNS_EVENTS; i++)
		many[i] = (struct proto_sns_event){ PROTO_SNS_STEP_COUNTER,
						    10 + i,
						    { proto_float_bits(1400.0f + (float)i) } };
	stage_events(many, PROTO_SNS_EVENTS);
	run(20);
	CHECK(read_part == 2 && board->hub->steps() == 1400 + PROTO_SNS_EVENTS - 1);

	/* Turned off: an activate with enable 0 and no batch. */
	from = got_n;
	board->hub->accel_set_enabled(false);
	board->hub->heart_rate_set_enabled(false);
	run(20);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_ACCEL, &c, from) >= 0 && !c.enable);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_HEART_RATE, &c, from) >= 0 && !c.enable);
	CHECK(find_cmd(PROTO_SNS_BATCH, PROTO_SNS_ACCEL, &c, from) < 0);
	CHECK(board->hub->heart_rate(NULL, NULL) == HUB_NONE);
}

static void pressure_tests(void)
{
	unsigned from = got_n;
	struct proto_sns_cmd c;
	int32_t p = 0;
	CHECK(board->hub->pressure_start());
	run(20);
	int b = find_cmd(PROTO_SNS_BATCH, 6, &c, from);
	CHECK(b >= 0 && c.period_ns == 1000000000);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, 6, &c, from) == b + 1 && c.enable);
	CHECK(!board->hub->pressure(&p));

	from = got_n;
	struct proto_sns_event e[] = { { 6, 20, { proto_float_bits(1013.25f) } },
				       { 6, 21, { proto_float_bits(1000.0f) } } };
	stage_events(e, 2);
	run(20);
	CHECK(board->hub->pressure(&p) && p == 4150272);
	CHECK(!board->hub->pressure(&p));
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, 6, &c, from) >= 0 && !c.enable);

	from = got_n;
	CHECK(board->hub->pressure_start());
	run(20);
	struct proto_sns_event bad[] = { { 6, 22, { proto_float_bits(0.0f) } } };
	stage_events(bad, 1);
	run(20);
	CHECK(!board->hub->pressure(&p));
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, 6, &c, from) >= 0 && c.enable);
	run(5000);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, 6, &c, from + 2) >= 0 && !c.enable);
	CHECK(board->hub->can_power_collapse());
}

static int last_battery(unsigned from)
{
	int level = -1;
	for (int i = find(WIRE_CHAN_DATA, PROTO_BATTERY, from); i >= 0;
	     i = find(WIRE_CHAN_DATA, PROTO_BATTERY, (unsigned)i + 1))
		level = proto_battery(got[i].body, got[i].len);
	return level;
}

/* The MCU is told the battery level once ready, on each change and
 * every 10 minutes. */
static void battery_tests(void)
{
	CHECK(last_battery(0) == 57);
	unsigned from = got_n;
	run(1000);
	CHECK(last_battery(from) == -1);
	battery = 56;
	run(20);
	CHECK(last_battery(from) == 56);
	from = got_n;
	run(599000);
	CHECK(last_battery(from) == -1);
	run(1100);
	CHECK(last_battery(from) == 56);
	battery = 57;
}

/* A packet the MCU refuses is sent again 100 ms later. */
static void retry_tests(void)
{
	unsigned from = got_n;
	refuse_next = true;
	board->hub->set_time();
	run(40);
	CHECK(find(WIRE_CHAN_DATA, PROTO_BOOT, from) < 0 && levels[DN_INT] == 0);
	run(150);
	CHECK(find(WIRE_CHAN_DATA, PROTO_BOOT, from) >= 0);
}

/* An MCU that started again says so with the resync flag, and is told
 * the mode and the sensors again. */
static void restart_tests(void)
{
	unsigned from = got_n;
	mcu_seq = 0;
	mcu_resync = true;
	struct proto_sns_event e[] = { { PROTO_SNS_STEP_COUNTER, 1, { proto_float_bits(3.0f) } } };
	stage_events(e, 1);
	run(50);
	CHECK(find(WIRE_CHAN_DATA, PROTO_NORMAL, from) >= 0);
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	struct proto_sns_cmd c;
	CHECK(find(WIRE_CHAN_DATA, PROTO_BOOT_ACK, from) >= 0);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_STEP_COUNTER, &c, from) >= 0 && c.enable);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_WRIST_TILT, &c, from) >= 0 && c.enable);
}

/* An MCU that stops taking packets is greeted again, then reset. */
static void dead_tests(void)
{
	alive = false;
	unsigned before = resets;
	board->hub->accel_set_enabled(true);
	run(4000);
	CHECK(resets == before);
	run(6000);
	CHECK(resets == before + 1);
	alive = true;
	unsigned from = got_n;
	run(1100);
	CHECK(find(WIRE_CHAN_DATA, PROTO_NORMAL, from) >= 0);
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	struct proto_sns_cmd c;
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_ACCEL, &c, from) >= 0 && c.enable);
}

/* Our firmware is watched for faults after each 377. A fault shows as
 * a bad header; it is checked over SWD, and the MCU greeted again once
 * it has started. A bad read without a fault is asked for again. */
static void fault_tests(void)
{
	unsigned from = got_n, before_naks = naks, checks = fault_checks;
	reply_ae = PROTO_AE_VERSION;
	faulted = true;
	memset(staged, 0, WIRE_HEADER);
	staged_len = WIRE_HEADER;
	read_part = 0;
	mcu_raise(UP_INT);
	run(50);
	CHECK(fault_checks == checks + 1 && naks == before_naks && !levels[UP_INT] &&
	      !levels[UP_ACK]);
	CHECK(find(WIRE_CHAN_DATA, PROTO_NORMAL, from) < 0);
	run(1100);
	CHECK(find(WIRE_CHAN_DATA, PROTO_NORMAL, from) >= 0);
	unsigned w = watches;
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	CHECK(watches == w + 1 && find(WIRE_CHAN_DATA, PROTO_BOOT_ACK, from) >= 0);
	struct proto_sns_cmd c;
	from = got_n;
	CHECK(board->hub->pressure_start());
	run(20);
	int on = find_cmd(PROTO_SNS_ACTIVATE, 6, &c, from);
	CHECK(on >= 0 && c.enable);
	run(5000);
	CHECK(find_cmd(PROTO_SNS_ACTIVATE, 6, &c, (unsigned)on + 1) >= 0 && !c.enable);

	/* A 377 from the stock firmware stops the watch. */
	reply_ae = 0;
	unsigned u = unwatches;
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	CHECK(unwatches == u + 1 && watches == w + 1);
}

/* The 374 waits for the MCU's 377, not longer. */
static void power_off_tests(void)
{
	unsigned from = got_n, u = unwatches;
	uint64_t t0 = now_us;
	hub_power_off();
	CHECK(unwatches > u);
	int i = find(WIRE_CHAN_DATA, PROTO_POWER_OFF, from);
	unsigned mode;
	struct proto_time t;
	CHECK(i >= 0 && proto_work_mode(got[i].body, got[i].len, &mode, &t) &&
	      mode == PROTO_MODE_POWER_OFF);
	CHECK(i > 0 && got[i - 1].id == PROTO_BATTERY);
	CHECK(now_us - t0 < 50000 && acks > 0 && !levels[UP_INT]);
}

/* Timepiece: the sensors off, 372, then 375 with the panel awake and
 * handed over; no 374 after it. */
static void timepiece_tests(void)
{
	CHECK(board->hub->init());
	run(50);
	unsigned before = got_n;
	panel_released = false;
	CHECK(!board->hub->timepiece());
	CHECK(got_n == before && !panel_released);
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	board->hub->heart_rate_set_enabled(true);
	run(50);
	unsigned from = got_n;
	panel_on = panel_shown = false;
	CHECK(board->hub->timepiece());
	struct proto_sns_cmd c;
	int hr = find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_HEART_RATE, &c, from);
	CHECK(hr >= 0 && !c.enable);
	int b = find(WIRE_CHAN_DATA, PROTO_BATTERY, from),
	    w = find(WIRE_CHAN_DATA, PROTO_WRISTBAND, from);
	CHECK(b > hr && w == b + 1);
	CHECK(b >= 0 && proto_battery(got[b].body, got[b].len) == 57);
	unsigned mode;
	struct proto_time t;
	CHECK(w >= 0 && proto_work_mode(got[w].body, got[w].len, &mode, &t) &&
	      mode == PROTO_MODE_WRISTBAND && t.time == 1764763200);
	CHECK(panel_on && panel_shown && panel_released);
	from = got_n;
	hub_power_off();
	CHECK(find(WIRE_CHAN_DATA, PROTO_POWER_OFF, from) < 0 && got_n == from);
}

/* A 375 that may or may not have reached the MCU still powers off, as
 * before, with the panel kept. */
static void wristband_lost_tests(void)
{
	CHECK(board->hub->init());
	run(50);
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	unsigned from = got_n;
	panel_released = false;
	alive = false;
	CHECK(board->hub->timepiece());
	CHECK(find(WIRE_CHAN_DATA, PROTO_WRISTBAND, from) < 0 && !panel_released);
	alive = true;
}

/* Held for SWD, the MCU gets nothing, its packets wait and it is never
 * reset; let go, it is greeted again with the 373. */
static void hold_tests(void)
{
	unsigned from = got_n, r = resets, u = unwatches;
	snshub_hold(true);
	CHECK(snshub_held() && !board->hub->can_power_collapse() && unwatches == u + 1);
	alive = false;
	board->hub->accel_set_enabled(false);
	struct proto_sns_event e[] = { { PROTO_SNS_STEP_COUNTER, 9, { proto_float_bits(77.0f) } } };
	stage_events(e, 1);
	run(20000);
	CHECK(got_n == from && resets == r && levels[DN_INT] == 0 && levels[UP_INT]);
	CHECK(board->hub->steps() != 77);
	hub_power_off();
	CHECK(got_n == from);
	alive = true;
	levels[UP_INT] = 0;
	staged_len = 0;
	snshub_hold(false);
	run(50);
	int n = find(WIRE_CHAN_DATA, PROTO_NORMAL, from);
	CHECK(n == (int)from && (got[n].flags & WIRE_FLAG_RESYNC));
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	struct proto_sns_cmd c;
	CHECK(find(WIRE_CHAN_DATA, PROTO_BOOT, from) > n &&
	      find_cmd(PROTO_SNS_ACTIVATE, PROTO_SNS_ACCEL, &c, from) > n && !c.enable);
	CHECK(!snshub_held() && resets == r);
}

/* Let go at the end of a long command, the task runs with the time the
 * main loop's pass started at: no hang is taken from that. */
static void stale_pass_tests(void)
{
	unsigned r = resets, c = captures;
	snshub_hold(true);
	uint32_t before = time_ms();
	run(177000);
	snshub_hold(false);
	task->run(before);
	run(50);
	stage_reply(PROTO_MODE_NORMAL);
	run(50);
	CHECK(resets == r && captures == c && board->hub->can_power_collapse());
}

void hub_power_off(void)
{
	if (board->hub->power_off)
		board->hub->power_off();
}

int main(void)
{
	hello_tests();
	sensor_tests();
	pressure_tests();
	battery_tests();
	retry_tests();
	restart_tests();
	fault_tests();
	dead_tests();
	power_off_tests();
	timepiece_tests();
	wristband_lost_tests();
	hold_tests();
	stale_pass_tests();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
