/* The OPPO Watch's Apollo3 seen from its APQ8009W, as the vendor's
 * snshub driver and daemon run it, over BLSP1 QUP4 in SPI mode 0. A
 * write raises dn_int, waits for the MCU's dn_ack, writes the packet in
 * 121-byte parts after the IO slave's write command 0x80, and is good if
 * dn_ack drops within 30 ms. The MCU raises up_int for a packet of its
 * own, which 256-byte reads after the read command 0x00 fetch; a short
 * pulse on up_ack takes it, one of 30 ms asks for it again. companion/
 * wire.h has the framing. The MCU only answers sensor commands once it
 * has taken a work mode message: 373 hands the panel to us, and the 377
 * it answers with is followed by 387, 386 and 384 as AsteroidOS sends
 * them. No answer gets the 373 again, then a reset on gpio 97. Nothing
 * here waits on the MCU for longer than a few ms, apart from the power
 * off's 374. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "hub.h"
#include "mcu_swd.h"
#include "display/display.h"
#include "sched.h"
#include "companion/proto.h"
#include "companion/wire.h"

#define PINS           (board->hub_pins)
#define SPI_HZ         16000000
#define CMD_WRITE      0x80
#define CMD_READ       0x00
#define DN_ACK_MS      400
#define DONE_MS        30
#define DONE_SPIN_US   2000
#define RETRY_MS       100
#define WRITE_TRIES    2
#define PART_GAP_US    200
#define ACK_PULSE_US   1000
#define NAK_MS         30
#define UP_LOW_MS      100
#define REPLY_MS       3000
#define SETTLE_MS      1000
#define HELLO_TRIES    4
#define HELLO_AGAIN_MS 60000
#define DOWN_AFTER     3
#define RESET_HIGH_MS  10
#define RESET_LOW_MS   50
#define POWER_OFF_MS   500
#define DRAIN_MS       500
#define BATTERY_MS     600000
#define QUEUE          8
#define MSG_MAX        64
#define MS2_PER_MG     0.00980665f
#define PRESSURE       6
#define PRESSURE_MS    5000

enum write_state {
	W_IDLE,
	W_ASK,
	W_SENT,
	W_PAUSE
};

enum hello {
	H_OFF,
	H_WAIT,
	H_SETTLE,
	H_READY,
	H_GAVE_UP
};

enum {
	S_ACCEL,
	S_STEPS,
	S_TILT,
	S_HR,
	S_LIGHT,
	S_ORIENT,
	S_PRESSURE,
	SUBS
};

static const struct {
	uint32_t handle, period_ms;
} sub_info[SUBS] = {
	[S_ACCEL] = { PROTO_SNS_ACCEL, 100 },     [S_STEPS] = { PROTO_SNS_STEP_COUNTER, 1000 },
	[S_TILT] = { PROTO_SNS_WRIST_TILT, 200 }, [S_HR] = { PROTO_SNS_HEART_RATE, 1000 },
	[S_LIGHT] = { PROTO_SNS_LIGHT, 500 },     [S_ORIENT] = { PROTO_SNS_ORIENTATION, 100 },
	[S_PRESSURE] = { PRESSURE, 1000 },
};

static struct {
	bool want, on, known;
} subs[SUBS];

static struct {
	uint8_t payload[MSG_MAX];
	uint8_t len;
} queue[QUEUE];

static unsigned q_head, q_n;

static bool started, up_edge, nak, up_low_wait, have_seq_in, resync_out = true, task_added;
static enum write_state w_state;
static enum hello hello;
static unsigned tries, fail_run, hello_tries;
static uint16_t seq_out, seq_in, sum_in;
static uint32_t w_t, nak_t, up_low_t, hello_t, battery_t;
/* The level the MCU was told last, or -1 for none yet. */
static int battery_sent = -1;
static uint8_t frame[WIRE_FRAME_MAX];
static unsigned frame_len;
static struct proto_reply reply;
static bool have_reply, mcu_ae, held;

static uint32_t steps = HUB_NONE, heart_bpm = HUB_NONE;
static uint8_t heart_status;
static unsigned heart_readings;
static bool tilted, have_accel, have_heading;
static int16_t accel_v[3];
static int32_t lux = -1;
static float heading;
static int heading_accuracy = -1;
static bool pressure_new, is_asleep;
static int32_t pressure;
static uint32_t pressure_t;

static struct {
	uint32_t sent, write_fails, lost, received, dups, bad, naks, events, unknown, resets,
		faults;
} count;

static bool task_run(uint32_t now);
static struct sched_task task = { .name = "snshub", .run = task_run };

static void wake(void)
{
	if (task_added)
		sched_post(&task);
}

static void up_int_irq(unsigned n)
{
	gpio_irq_ack(n);
	up_edge = true;
	wake();
}

static void dn_ack_irq(unsigned n)
{
	gpio_irq_ack(n);
	wake();
}

static void spi_cmd(const uint8_t *tx, uint8_t *rx, unsigned n)
{
	gpio_set(PINS.cs, 0);
	spi_xfer(PINS.spi, tx, rx, n);
	gpio_set(PINS.cs, 1);
}

static bool enqueue(const uint8_t *p, unsigned n)
{
	if (q_n == QUEUE || n > MSG_MAX || !n)
		return false;
	unsigned i = (q_head + q_n++) % QUEUE;
	memcpy(queue[i].payload, p, n);
	queue[i].len = (uint8_t)n;
	wake();
	return true;
}

static bool send_framework(uint16_t id, const uint8_t *body, int len)
{
	uint8_t env[MSG_MAX];
	if (len < 0)
		return false;
	unsigned n = wire_wrap(env, sizeof env, WIRE_CHAN_DATA, id, body, (unsigned)len);
	return n && enqueue(env, n);
}

static bool send_sensor(const struct proto_sns_cmd *c)
{
	uint8_t body[48], env[MSG_MAX];
	int len = proto_sns_cmd_put(body, sizeof body, c);
	if (len < 0)
		return false;
	unsigned n = wire_wrap_raw(env, sizeof env, WIRE_CHAN_SENSORS, body, (unsigned)len);
	return n && enqueue(env, n);
}

/* The firmware keeps local time, so the MCU gets it with no zone. */
static struct proto_time now_time(void)
{
	return (struct proto_time){ rtc_is_valid() ? (int32_t)rtc_read() : 0, 0 };
}

static void forget_subs(void)
{
	for (unsigned i = 0; i < SUBS; i++)
		subs[i].known = false;
}

static void hello_send(uint32_t now)
{
	uint8_t body[24];
	struct proto_time t = now_time();
	hello_tries++;
	hello = H_WAIT;
	hello_t = now;
	have_reply = false;
	if (!send_framework(PROTO_NORMAL, body,
			    proto_work_mode_put(body, sizeof body, PROTO_MODE_NORMAL, &t)))
		log_printf("snshub: normal mode not queued\n");
}

/* As the vendor kernel's reset: high for 10 ms, then 50 ms for the MCU
 * to start. */
static void reset_mcu(void)
{
	count.resets++;
	have_seq_in = false;
	mcu_unwatch();
	gpio_set(PINS.reset, 1);
	delay_ms(RESET_HIGH_MS);
	gpio_set(PINS.reset, 0);
	delay_ms(RESET_LOW_MS);
	wdt_feed();
}

static void hello_start(uint32_t now)
{
	hello_tries = 0;
	have_seq_in = false;
	if (q_n > (w_state == W_IDLE ? 0u : 1u))
		q_n = w_state == W_IDLE ? 0u : 1u;
	forget_subs();
	hello_send(now);
}

static void got_reply(const uint8_t *p, unsigned n, uint32_t now)
{
	struct proto_reply r;
	if (!proto_reply_get(p, n, &r)) {
		count.bad++;
		log_printf("snshub: malformed work mode response\n");
		return;
	}
	for (char *c = r.build; *c; c++)
		if ((unsigned char)*c < ' ' || *c == 0x7f)
			*c = '?';
	if (r.ae_proto < 2)
		mcu_unwatch();
	reply = r;
	have_reply = true;
	mcu_ae = r.ae_proto != 0;
	log_printf(
		"snshub: MCU in mode %u, was %u, reboot reason %u, time %ld zone %ld, %s firmware\n",
		r.mode, r.last_mode, r.reboot, (long)r.time.time, (long)r.time.zone_min,
		mcu_ae ? "asteroid-embedded" : "vendor");
	if (r.build[0])
		log_printf("snshub: MCU build %s%s%s\n", r.build,
			   strcmp(r.build, build_id) ? ", the AP runs " : "",
			   strcmp(r.build, build_id) ? build_id : "");
	if (hello != H_WAIT && hello != H_SETTLE && hello != H_GAVE_UP)
		return;
	uint8_t body[32];
	struct proto_time t = now_time();
	send_framework(PROTO_BOOT_ACK, body, 0);
	send_framework(PROTO_BOOT, body, proto_boot_put(body, sizeof body, &t));
	send_framework(PROTO_OOBE, body, proto_oobe_put(body, sizeof body));
	hello = H_READY;
	forget_subs();
	battery_sent = -1;
	log_printf("snshub: ready after %u tries\n", hello_tries);
	if (r.ae_proto >= 2)
		mcu_watch();
}

static float word_float(uint32_t w)
{
	float f;
	memcpy(&f, &w, sizeof f);
	return f;
}

static int16_t to_mg(float ms2)
{
	float mg = ms2 / MS2_PER_MG;
	return !(mg > -32768.0f) ? -32768 : !(mg < 32767.0f) ? 32767 : (int16_t)mg;
}

static uint32_t to_count(float f)
{
	return !(f >= 0.0f) ? 0 : f >= 4294967040.0f ? 0xffffff00u : (uint32_t)f;
}

static void want(unsigned s, bool on);

static int32_t pressure_of(float hpa)
{
	return hpa >= 260.0f && hpa <= 1260.0f ? (int32_t)(hpa * 4096.0f + 0.5f) : 0;
}

static void event(const struct proto_sns_event *e)
{
	float f = word_float(e->word[0]);
	count.events++;
	switch (e->handle) {
	case PROTO_SNS_ACCEL:
		for (unsigned i = 0; i < 3; i++)
			accel_v[i] = to_mg(word_float(e->word[i]));
		have_accel = true;
		break;
	case PROTO_SNS_STEP_COUNTER:
		steps = to_count(f);
		break;
	case PROTO_SNS_WRIST_TILT:
		tilted = true;
		break;
	case PROTO_SNS_HEART_RATE:
		if ((int32_t)e->word[1] == PROTO_SNS_NO_CONTACT) {
			heart_bpm = HUB_NONE;
			heart_status = 0;
		} else if (f >= 1.0f && f < 256.0f) {
			heart_bpm = (uint32_t)f;
			heart_status = (int32_t)e->word[1] > 0 ? (uint8_t)e->word[1] : 0;
			heart_readings++;
		}
		break;
	case PROTO_SNS_LIGHT:
		lux = (int32_t)to_count(f);
		break;
	case PROTO_SNS_ORIENTATION:
		if (f >= 0.0f && f <= 360.0f) {
			heading = f;
			int8_t a = (int8_t)(e->word[3] & 0xff);
			heading_accuracy = a >= 0 && a <= 3 ? a : -1;
			have_heading = true;
		}
		break;
	case PRESSURE: {
		int32_t p = pressure_of(f);
		if (subs[S_PRESSURE].want && !pressure_new && p) {
			pressure = p;
			pressure_new = true;
			want(S_PRESSURE, false);
		}
		break;
	}
	case PROTO_SNS_META:
		break;
	default:
		count.unknown++;
	}
}

static void deliver(const uint8_t *p, unsigned n, uint32_t now)
{
	struct wire_msg m;
	if (!wire_unwrap(p, n, &m)) {
		count.bad++;
		return;
	}
	if (m.framework) {
		if (m.id == PROTO_REPLY)
			got_reply(m.body, m.len, now);
		else
			log_printf("snshub: message %u on channel %u, %u bytes\n", m.id, m.chan,
				   m.len);
		return;
	}
	if (m.chan != WIRE_CHAN_SENSORS) {
		count.unknown++;
		return;
	}
	struct proto_sns_event e[PROTO_SNS_EVENTS];
	int k = proto_sns_report_get(m.body, m.len, e, PROTO_SNS_EVENTS);
	if (k < 0)
		count.bad++;
	for (int i = 0; i < k; i++)
		event(&e[i]);
}

/* A packet the MCU sent again because our answer went astray is taken
 * and dropped; one with the resync flag after others means the MCU
 * started again and has lost what it was told. */
static bool take_seq(const struct wire_header *h, uint32_t now)
{
	if (have_seq_in && h->seq == seq_in && h->sum == sum_in) {
		count.dups++;
		return false;
	}
	if (have_seq_in && (h->flags & WIRE_FLAG_RESYNC) && hello == H_READY) {
		log_printf("snshub: MCU started again\n");
		hello_start(now);
	}
	have_seq_in = true;
	seq_in = h->seq;
	sum_in = h->sum;
	return true;
}

static void read_packet(uint32_t now)
{
	static uint8_t tx_buf[1 + WIRE_READ_SPAN], rx_buf[1 + WIRE_READ_SPAN];
	static struct wire_rx receiver;
	enum wire_error err = WIRE_OK;
	enum wire_rx_state st = WIRE_RX_BAD;
	tx_buf[0] = CMD_READ;
	wire_rx_start(&receiver);
	for (unsigned part = 0; part < wire_read_parts(WIRE_PAYLOAD_MAX); part++) {
		if (part)
			delay_us(PART_GAP_US);
		spi_cmd(tx_buf, rx_buf, sizeof rx_buf);
		st = wire_read_part(&receiver, rx_buf + 1, &err);
		if (st != WIRE_RX_MORE)
			break;
	}
	if (st == WIRE_RX_BAD && err == WIRE_BAD_HEADER && mcu_fault_check()) {
		count.faults++;
		log_printf("snshub: MCU faulted, greeting it again\n");
		have_seq_in = false;
		if (q_n > (w_state == W_IDLE ? 0u : 1u))
			q_n = w_state == W_IDLE ? 0u : 1u;
		forget_subs();
		hello_tries = 0;
		hello = H_SETTLE;
		hello_t = now;
		up_low_wait = true;
		up_low_t = now;
		return;
	}
	if (st != WIRE_RX_DONE) {
		count.naks++;
		gpio_set(PINS.up_ack, 1);
		nak = true;
		nak_t = now;
		return;
	}
	gpio_set(PINS.up_ack, 1);
	delay_us(ACK_PULSE_US);
	gpio_set(PINS.up_ack, 0);
	up_low_wait = true;
	up_low_t = now;
	count.received++;
	if (take_seq(&receiver.header, now))
		deliver(receiver.buf + WIRE_HEADER, receiver.header.len, now);
}

static void read_side(uint32_t now)
{
	if (nak) {
		if (now - nak_t < NAK_MS)
			return;
		gpio_set(PINS.up_ack, 0);
		nak = false;
		up_low_wait = true;
		up_low_t = now;
	}
	if (up_low_wait) {
		if (gpio_get(PINS.up_int) && now - up_low_t < UP_LOW_MS)
			return;
		up_low_wait = false;
		up_edge = false;
	}
	if (w_state == W_SENT || !(up_edge || gpio_get(PINS.up_int)))
		return;
	up_edge = false;
	if (gpio_get(PINS.up_int))
		read_packet(now);
}

static void write_end(bool ok, uint32_t now)
{
	gpio_set(PINS.dn_int, 0);
	if (ok) {
		count.sent++;
		seq_out++;
		resync_out = false;
		tries = 0;
		fail_run = 0;
		q_head = (q_head + 1) % QUEUE;
		q_n--;
		w_state = W_IDLE;
		return;
	}
	count.write_fails++;
	w_state = W_PAUSE;
	w_t = now;
	if (++tries < WRITE_TRIES)
		return;
	tries = 0;
	count.lost++;
	q_head = (q_head + 1) % QUEUE;
	q_n--;
	forget_subs();
	/* An MCU that takes nothing is greeted again, which resets it if
	 * it does not answer. */
	if (++fail_run >= DOWN_AFTER) {
		count.lost += q_n;
		q_n = 0;
		if (hello == H_READY)
			hello_start(now);
	}
}

static void write_parts(void)
{
	static uint8_t tx_buf[1 + WIRE_WRITE_PART + 1];
	tx_buf[0] = CMD_WRITE;
	for (unsigned i = 0; i < wire_write_parts(frame_len - WIRE_HEADER); i++) {
		if (i)
			delay_us(PART_GAP_US);
		wire_write_part(frame, frame_len, i, tx_buf + 1);
		spi_cmd(tx_buf, NULL, sizeof tx_buf);
	}
}

static void write_side(uint32_t now)
{
	switch (w_state) {
	case W_IDLE:
		if (!q_n || nak)
			return;
		frame_len = WIRE_HEADER + queue[q_head].len;
		memcpy(frame + WIRE_HEADER, queue[q_head].payload, queue[q_head].len);
		wire_header_put(frame, seq_out, resync_out ? WIRE_FLAG_RESYNC : 0,
				frame + WIRE_HEADER, queue[q_head].len);
		gpio_set(PINS.dn_int, 1);
		w_state = W_ASK;
		w_t = now;
		return;
	case W_ASK:
		if (!gpio_get(PINS.dn_ack)) {
			if (now - w_t >= DN_ACK_MS)
				write_end(false, now);
			return;
		}
		write_parts();
		w_state = W_SENT;
		w_t = now;
		for (uint32_t t0 = time_us(); time_us() - t0 < DONE_SPIN_US;)
			if (!gpio_get(PINS.dn_ack)) {
				write_end(true, now);
				return;
			}
		return;
	case W_SENT:
		if (now - w_t >= DONE_MS)
			write_end(false, now);
		else if (!gpio_get(PINS.dn_ack))
			write_end(true, now);
		return;
	case W_PAUSE:
		if (now - w_t >= RETRY_MS)
			w_state = W_IDLE;
		return;
	}
}

static void hello_side(uint32_t now)
{
	uint32_t gone = now - hello_t;
	if (hello == H_WAIT && gone >= REPLY_MS) {
		if (hello_tries >= HELLO_TRIES) {
			hello = H_GAVE_UP;
			log_printf("snshub: no answer from the MCU after %u tries\n", hello_tries);
		} else if (hello_tries == 1)
			hello_send(now);
		else {
			log_printf("snshub: no answer from the MCU, resetting it\n");
			mcu_save_blackbox("hang");
			reset_mcu();
			hello = H_SETTLE;
			hello_t = now;
		}
	} else if (hello == H_SETTLE && gone >= SETTLE_MS)
		hello_send(now);
	else if (hello == H_GAVE_UP && gone >= HELLO_AGAIN_MS) {
		hello_tries = 0;
		hello_send(now);
	}
}

/* batch before activate, as the HAL sends them. */
static void subs_side(uint32_t now)
{
	if (hello != H_READY)
		return;
	for (unsigned i = 0; i < SUBS; i++) {
		if (subs[i].known && subs[i].on == subs[i].want)
			continue;
		if (q_n + 2 > QUEUE)
			return;
		struct proto_sns_cmd c = { .op = PROTO_SNS_BATCH,
					   .handle = sub_info[i].handle,
					   .period_ns =
						   (uint64_t)sub_info[i].period_ms * 1000000u };
		if (subs[i].want)
			send_sensor(&c);
		c = (struct proto_sns_cmd){ .op = PROTO_SNS_ACTIVATE,
					    .handle = sub_info[i].handle,
					    .enable = subs[i].want,
					    .time_ns = (uint64_t)now * 1000000u };
		send_sensor(&c);
		subs[i].on = subs[i].want;
		subs[i].known = true;
	}
}

static bool send_battery(uint32_t now)
{
	uint8_t body[16];
	uint32_t percent = batt_get_percent();
	if (!send_framework(PROTO_BATTERY, body, proto_battery_put(body, sizeof body, percent)))
		return false;
	battery_sent = (int)percent;
	battery_t = now;
	return true;
}

/* The MCU shows the battery level on its own screens, so it gets each
 * change, and every BATTERY_MS at least. */
static void battery_side(uint32_t now)
{
	if (hello != H_READY || q_n == QUEUE)
		return;
	if (battery_sent != (int)batt_get_percent() || now - battery_t >= BATTERY_MS)
		send_battery(now);
}

static uint32_t next_ms(uint32_t now)
{
	uint32_t next = UINT32_MAX;
#define DUE(cond, t, ms)                             \
	if (cond) {                                  \
		uint32_t left = ms_left(t, ms, now); \
		next = left < next ? left : next;    \
	}
	DUE(nak, nak_t, NAK_MS);
	DUE(up_low_wait, up_low_t, UP_LOW_MS);
	DUE(w_state == W_ASK, w_t, DN_ACK_MS);
	DUE(w_state == W_SENT, w_t, DONE_MS);
	DUE(w_state == W_PAUSE, w_t, RETRY_MS);
	DUE(hello == H_WAIT, hello_t, REPLY_MS);
	DUE(hello == H_SETTLE, hello_t, SETTLE_MS);
	DUE(hello == H_GAVE_UP, hello_t, HELLO_AGAIN_MS);
	DUE(hello == H_READY, battery_t, BATTERY_MS);
#undef DUE
	if (w_state == W_IDLE && q_n && !nak)
		next = 0;
	return next;
}

static void step(uint32_t now)
{
	static uint32_t last;
	if (!started || held)
		return;
	/* A main loop pass that ran a long console command, such as a flash
	 * that let go of the MCU, comes here with a time from before it. */
	if ((int32_t)(now - last) < 0)
		now = last;
	last = now;
	read_side(now);
	write_side(now);
	read_side(now);
	hello_side(now);
	if (subs[S_PRESSURE].want && now - pressure_t >= PRESSURE_MS)
		want(S_PRESSURE, false);
	subs_side(now);
	battery_side(now);
	if (task_added) {
		uint32_t next = next_ms(now);
		if (next == UINT32_MAX)
			sched_cancel(&task);
		else
			sched_after(&task, now, next);
	}
}

static bool task_run(uint32_t now)
{
	step(now);
	return false;
}

static void line_out(uint8_t pin)
{
	gpio_set(pin, 0);
	gpio_config(pin, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
}

/* With the MCU halted or gone its lines read low. */
static bool snshub_init(void)
{
	line_out(PINS.dn_int);
	line_out(PINS.up_ack);
	line_out(PINS.reset);
	if (PINS.swdclk) {
		line_out(PINS.swdclk);
		gpio_config(PINS.swdio, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	}
	gpio_set(PINS.cs, 1);
	gpio_config(PINS.cs, 0, GPIO_OUTPUT, GPIO_PULL_UP, 2);
	gpio_config(PINS.dn_ack, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_config(PINS.up_int, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	const uint8_t spi_pins[3] = { PINS.gpio, PINS.gpio + 1, PINS.gpio + 3 };
	if (spi_init(PINS.spi, spi_pins, PINS.func, 0, SPI_HZ)) {
		log_printf("snshub: no spi\n");
		return false;
	}
	gpio_irq_config(PINS.up_int, GPIO_IRQ_EDGE_RISING, up_int_irq);
	gpio_irq_config(PINS.dn_ack, GPIO_IRQ_EDGE_RISING, dn_ack_irq);
	gpio_irq_enable(PINS.up_int);
	gpio_irq_enable(PINS.dn_ack);
	if (PINS.mpm)
		wake_pin_set(PINS.mpm, WAKE_PIN_HIGH);
	task_added = sched_add(&task);
	started = true;
	subs[S_STEPS].want = true;
	uint32_t now = time_ms();
	hello_start(now);
	step(now);
	return true;
}

static void snshub_poll(void)
{
	step(time_ms());
}

/* 386 sets the MCU's clock without a change of mode. */
static void snshub_set_time(void)
{
	uint8_t body[32];
	struct proto_time t = now_time();
	if (hello == H_READY)
		send_framework(PROTO_BOOT, body, proto_boot_put(body, sizeof body, &t));
}

static void want(unsigned s, bool on)
{
	if (subs[s].want != on) {
		subs[s].want = on;
		wake();
	}
}

static uint32_t snshub_steps(void)
{
	return steps;
}

static bool snshub_tilted(void)
{
	bool t = tilted;
	tilted = false;
	return t;
}

static bool snshub_tilt_set_enabled(bool enabled)
{
	want(S_TILT, enabled);
	if (!enabled)
		tilted = false;
	return true;
}

static void snshub_accel_set_enabled(bool enabled)
{
	if (!enabled)
		have_accel = false;
	want(S_ACCEL, enabled);
}

static bool snshub_accel(int16_t v[3])
{
	if (!subs[S_ACCEL].want || !have_accel)
		return false;
	memcpy(v, accel_v, sizeof accel_v);
	have_accel = false;
	return true;
}

static void snshub_heart_rate_set_enabled(bool enabled)
{
	if (enabled != subs[S_HR].want) {
		heart_bpm = HUB_NONE;
		heart_status = 0;
		heart_readings = 0;
	}
	want(S_HR, enabled);
}

static uint32_t snshub_heart_rate(uint8_t *status, unsigned *readings)
{
	bool on = subs[S_HR].want;
	if (status)
		*status = heart_status;
	if (readings)
		*readings = on ? heart_readings : 0;
	return on ? heart_bpm : HUB_NONE;
}

static void snshub_compass_set_enabled(bool enabled)
{
	if (!enabled) {
		have_heading = false;
		heading_accuracy = -1;
	}
	want(S_ORIENT, enabled);
}

static int snshub_heading(float *degrees)
{
	if (!subs[S_ORIENT].want || !have_heading)
		return -1;
	*degrees = heading;
	return heading_accuracy;
}

static bool snshub_pressure_start(void)
{
	if (!started || held || hello != H_READY || is_asleep)
		return false;
	if (!subs[S_PRESSURE].want) {
		pressure_new = false;
		pressure_t = time_ms();
		want(S_PRESSURE, true);
	}
	return true;
}

static bool snshub_pressure(int32_t *p)
{
	if (!pressure_new)
		return false;
	pressure_new = false;
	*p = pressure;
	return true;
}

static void snshub_device_changed(struct device_state now, struct device_state was)
{
	if (now.awake == was.awake)
		return;
	is_asleep = !now.awake;
	if (is_asleep && started && !held)
		want(S_PRESSURE, false);
}

static bool snshub_can_power_collapse(void)
{
	if (!started)
		return true;
	if (held)
		return false;
	if (w_state != W_IDLE || q_n || nak || up_low_wait || gpio_get(PINS.up_int) ||
	    hello == H_WAIT || hello == H_SETTLE)
		return false;
	if (hello == H_READY)
		for (unsigned i = 0; i < SUBS; i++)
			if (!subs[i].known || subs[i].on != subs[i].want)
				return false;
	return true;
}

/* 374 before the AP goes down, as AsteroidOS sends it: the MCU then
 * keeps the screen dark until the next boot resets it. */
static void snshub_power_off(void)
{
	if (!started || held || hello != H_READY)
		return;
	uint8_t body[24];
	struct proto_time t = now_time();
	send_battery(time_ms());
	have_reply = false;
	if (!send_framework(PROTO_POWER_OFF, body,
			    proto_work_mode_put(body, sizeof body, PROTO_MODE_POWER_OFF, &t)))
		return;
	hello = H_OFF;
	mcu_unwatch();
	uint32_t t0 = time_ms();
	while (time_ms() - t0 < POWER_OFF_MS && (q_n || !have_reply)) {
		step(time_ms());
		delay_us(500);
		wdt_feed();
	}
}

/* Until the queue is out or ms pass: whether every packet got through. */
static bool drain(uint32_t ms)
{
	uint32_t t0 = time_ms(), lost = count.lost;
	while ((q_n || w_state != W_IDLE) && time_ms() - t0 < ms) {
		step(time_ms());
		delay_us(500);
		wdt_feed();
	}
	return !q_n && w_state == W_IDLE && count.lost == lost;
}

static bool send_wristband(void)
{
	uint8_t body[24];
	struct proto_time t = now_time();
	return send_framework(PROTO_WRISTBAND, body,
			      proto_work_mode_put(body, sizeof body, PROTO_MODE_WRISTBAND, &t)) &&
	       drain(DRAIN_MS);
}

/* Settings' Timepiece, as WearOS's power saver mode hands the watch
 * over: the sensors off, the battery level, then 375 with the panel
 * awake, which the MCU takes over at once and gives no 377 for. The
 * MCU keeps showing the time from then on, so no 374 follows. */
static bool snshub_timepiece(void)
{
	if (!started || held || hello != H_READY) {
		log_printf("snshub: MCU not ready, no timepiece\n");
		return false;
	}
	for (unsigned i = 0; i < SUBS; i++)
		subs[i].want = false;
	step(time_ms());
	if (!drain(DRAIN_MS))
		log_printf("snshub: sensors not all turned off\n");
	hello = H_OFF;
	mcu_unwatch();
	if (!display_is_showing()) {
		display_wake_hidden();
		display_show();
	}
	if (!send_battery(time_ms()) || !drain(DRAIN_MS))
		log_printf("snshub: battery level not sent\n");
	if (!send_wristband()) {
		delay_ms(RETRY_MS);
		if (!send_wristband()) {
			log_printf("snshub: wristband mode not sent, powering off anyway\n");
			hello = H_READY;
			return true;
		}
	}
	display_release();
	log_printf("snshub: timepiece\n");
	return true;
}

/* While SWD has the MCU, halted, reset or flashed by it, nothing is
 * sent to it, taken from it or done to its reset line. Letting go
 * greets it again, and its 373 hands the panel back. */
void snshub_hold(bool on)
{
	if (on == held)
		return;
	held = on;
	if (!started)
		return;
	if (on) {
		mcu_unwatch();
		gpio_set(PINS.dn_int, 0);
		gpio_set(PINS.up_ack, 0);
		w_state = W_IDLE;
		nak = up_low_wait = up_edge = false;
		if (task_added)
			sched_cancel(&task);
		log_printf("snshub: held for SWD\n");
		return;
	}
	log_printf("snshub: let go by SWD\n");
	resync_out = true;
	uint32_t now = time_ms();
	hello_start(now);
	step(now);
}

bool snshub_is_held(void)
{
	return held;
}

static void snshub_status(say_fn say)
{
	static const char *const hellos[] = { "off", "waiting for the MCU", "MCU resetting",
					      "ready", "MCU not answering" };
	static const char *const writes[] = { "idle", "asking", "written", "pausing" };
	say("snshub: %s%s, write %s, %u queued, lines dn_int %u dn_ack %u up_int %u up_ack %u\n",
	    hellos[hello], held ? " (held for SWD)" : "", writes[w_state], q_n,
	    gpio_get(PINS.dn_int), gpio_get(PINS.dn_ack), gpio_get(PINS.up_int),
	    gpio_get(PINS.up_ack));
	say("snshub: sent %lu, failed writes %lu, lost %lu; received %lu, again %lu, bad %lu, asked again %lu; resets %lu, faults %lu\n",
	    count.sent, count.write_fails, count.lost, count.received, count.dups, count.bad,
	    count.naks, count.resets, count.faults);
	say("snshub: %lu events, %lu unknown, steps %ld, lux %ld, heart rate %ld, pressure %ld/4096 hPa\n",
	    count.events, count.unknown, (long)steps, (long)lux, (long)heart_bpm, (long)pressure);
	if (have_reply)
		say("snshub: MCU mode %u, last %u, reboot reason %u, %s firmware (%u)\n",
		    reply.mode, reply.last_mode, reply.reboot,
		    mcu_ae ? "asteroid-embedded" : "vendor", reply.ae_proto);
	if (have_reply && reply.build[0])
		say("snshub: MCU build %s\n", reply.build);
}

static bool snshub_light_init(void)
{
	return true;
}

static void snshub_light_keep(bool on)
{
	if (!on)
		lux = -1;
	want(S_LIGHT, on);
}

static void snshub_light_start(void)
{
	want(S_LIGHT, true);
}

static int32_t snshub_light_finish(void)
{
	return subs[S_LIGHT].want ? lux : -1;
}

const struct light_driver light_snshub = {
	.init = snshub_light_init,
	.start = snshub_light_start,
	.finish = snshub_light_finish,
	.keep = snshub_light_keep,
};

const struct hub_driver hub_snshub = {
	.init = snshub_init,
	.poll = snshub_poll,
	.set_time = snshub_set_time,
	.get_steps = snshub_steps,
	.heart_rate_set_enabled = snshub_heart_rate_set_enabled,
	.get_heart_rate = snshub_heart_rate,
	.take_tilt = snshub_tilted,
	.tilt_set_enabled = snshub_tilt_set_enabled,
	.accel_set_enabled = snshub_accel_set_enabled,
	.take_accel = snshub_accel,
	.can_power_collapse = snshub_can_power_collapse,
	.status = snshub_status,
	.compass_set_enabled = snshub_compass_set_enabled,
	.get_heading = snshub_heading,
	.pressure_start = snshub_pressure_start,
	.take_pressure = snshub_pressure,
	.device_changed = snshub_device_changed,
	.power_off = snshub_power_off,
	.show_timepiece = snshub_timepiece,
};
