/* rinato's sensor hub, a microcontroller on SPI. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "off_wrist.h"
#include "sched.h"
#include "sensors/hub.h"
#include "sensors/pedometer.h"
#include "sensors/raise.h"
#include "sensors/ssp_proto.h"
#include "storage/storage.h"

#define PINS         (board->hub_pins)
#define SPI_HZ       5000000
#define RESET_LOW_MS 200
/* Quick reset pulses in a row start the hub's bootloader. */
#define RESET_GAP_MS 5000
#define RESETS_MAX   20
/* Asked within 300 ms of a reset, the hub stays silent until the next one. */
#define BOOT_MS         1500
#define READY_MS        1500
#define REPLY_MS        1000
#define POLL_MS         3
#define SPIN_US         1000
#define RETRY_MS        500
#define FAILS_MAX       4
#define PICKUP_FAILS    3
#define HR_FAILS        3
#define STUCK_MS        100
#define REARM_MS        10
#define HR_POWER_MS     20
#define HR_RETRY_MS     10000
#define PIECE           1024
#define FRAME_MAX       16384
#define DRAIN_MAX       3072
#define DRAIN_PIECE     64
#define STOPPED_MS      2000
#define DEBUG_LINES     50
#define ACCEL_MS        PEDOMETER_PERIOD_MS
#define ACCEL_ASLEEP_MS 80
#define ACCEL_HOLD_MAX  149
#define HR_MS           100
#define STEPS_AWAKE_MS  1000
#define STEPS_ASLEEP_MS 10000
#define RAISE_MS        500
#define GAP_MS          (RESAMPLE_MAX * PEDOMETER_PERIOD_MS)
#define BPM_MIN         30
#define BPM_MAX         240
#define SAMPLE_BYTES    12
#define LIBRARY_FAILS   3
#define REPORT_MS       5000
#define REPORT_OFF_MS   300
/* More steps than this in a report are a misread one. */
#define STEPS_PER_S 5
#define STEPS_SPARE 50

enum hub_state {
	H_OFF,
	H_GAP,
	H_RESET,
	H_BOOT,
	H_INIT,
	H_READY,
	H_GAVE_UP
};

enum msg_state {
	M_IDLE,
	M_ASK,
	M_SENT,
	M_REPLY
};

enum op {
	OP_WHOAMI,
	OP_POSITION,
	OP_MATRIX,
	OP_SCAN,
	OP_FIRMWARE,
	OP_DUMP_CHECK,
	OP_GYRO_CAL,
	OP_ACCEL_CAL,
	OP_DUMPMODE,
	OP_SETUP_END,
	OP_AP = OP_SETUP_END,
	OP_SUSPEND,
	OP_ACCEL,
	OP_HR,
	OP_PICKUP,
	OP_REPORT,
	OP_LIBRARY,
	OP_NONE
};

struct msg {
	enum op op;
	uint8_t cmd;
	uint16_t options, len;
	uint8_t buf[32];
};

struct stream {
	bool on;
	uint32_t delay_ms, latency_ms;
};

struct told {
	int asleep, suspended; /* -1 unknown */
	struct stream accel, heart_rate;
	bool pickup, library;
};

static const struct told told_nothing = { .asleep = -1, .suspended = -1 };

static enum hub_state hub_state;
static enum msg_state m_state;
static enum op setup;
static struct msg cur, late;
static bool have_late, cur_served;
static uint32_t hub_t, m_t, fail_t, reset_t;
static struct told told, telling;
static struct sched_task task;
static bool task_added, started;
static volatile uint32_t edges;
static uint32_t served, low_t;
static bool low, low_served;
static unsigned tries, fails, debug_lines;
static uint8_t frame[PIECE];

static bool asleep, off_wrist, steps_off, accel_wanted, tilt_wanted, hr_wanted, hr_refused,
	hr_powered, hr_supply_failed;
static uint32_t hr_power_t, hr_refused_t, pickup_t;
static unsigned hr_fails;
static bool pickup_fired, pickup_refused;
static unsigned pickup_fails;
static bool raise_here, suspend_too;
static uint32_t hold_asleep_ms = STEPS_ASLEEP_MS, turnaround_us = 200;

/* The hub's step library. While it counts, our own steps are left out. */
static struct {
	bool wanted, refused, counts;
	bool ask, waiting, answered, behind;
	unsigned fails;
	uint32_t asked_t, report_t;
} library = { .wanted = true };

static uint32_t steps_counted, steps_late;

static int16_t cal[2][3];
static struct pedometer pedo;
static struct resample resampler;
static struct raise raise;
static uint32_t sample_t;
static bool have_sample, have_accel, tilt;
static int16_t accel_v[3];
static uint32_t heart_bpm = HUB_NONE;
static unsigned heart_readings;
static uint32_t scanned, firmware;

static struct {
	uint32_t sent, timeouts, frames, bad, resets, restarts, samples, gaps, pickups, raises,
		heart_rates;
	uint32_t stuck, reports, reports_refused;
} count;

static void wake(void)
{
	if (task_added)
		sched_post(&task);
}

static void up_int_irq(unsigned n)
{
	edges++;
	wake();
}

static int transfer(const uint8_t *tx, uint8_t *rx, unsigned n)
{
	gpio_set(PINS.cs, 0);
	int ret = spi_xfer(PINS.spi, tx, rx, n);
	gpio_set(PINS.cs, 1);
	return ret;
}

static void reset_low(uint32_t now)
{
	gpio_set(PINS.reset, 0);
	hub_state = H_RESET;
	hub_t = now;
	count.resets++;
}

static void stream_ended(void)
{
	if (have_sample)
		pedometer_gap(&pedo, STOPPED_MS);
	have_sample = have_accel = false;
}

static bool library_on(void)
{
	return library.wanted && !library.refused && !steps_off;
}

static void library_request(void)
{
	if (told.library && !library.waiting)
		library.ask = true;
}

static void library_stopped(void)
{
	/* A walk begun before this is in the library's count. */
	if (library.counts)
		pedometer_gap(&pedo, STOPPED_MS);
	library.counts = library.ask = library.waiting = library.answered = false;
}

static void library_failed(const char *why)
{
	if (++library.fails < LIBRARY_FAILS)
		return;
	log_printf("ssp: step library %s, counting from samples\n", why);
	library.refused = true;
	library_stopped();
}

static void library_forget(void)
{
	bool starting = told.library || (m_state != M_IDLE && cur.op == OP_LIBRARY);
	if (library.counts)
		log_printf("ssp: step library stopped, steps since its last report are lost\n");
	if (starting && !library.answered && library_on())
		library_failed("stops the hub");
	library_stopped();
}

static void library_report(const struct ssp_packet *packet, uint32_t now)
{
	uint32_t steps = ssp_lib_steps(packet);
	if (!told.library)
		return;
	uint32_t max = (now - library.report_t) / 1000 * STEPS_PER_S + STEPS_SPARE;
	if (steps > max) {
		if (count.reports_refused++ < 10)
			log_printf("ssp: report of %lu steps left out\n", steps);
		return;
	}
	count.reports++;
	library.report_t = now;
	library.fails = 0;
	if (library.counts) {
		steps_counted += steps;
		if (library.behind)
			steps_late += steps;
	}
	if (packet->reply && !asleep)
		library.behind = false;
	if (!library.waiting)
		return;
	library.waiting = false;
	library.answered = true;
	/* Changed only here, as a report ends what the library has counted. */
	if (library_on())
		library.counts = true;
	else
		library_stopped();
}

static void library_side(uint32_t now)
{
	if (!library.waiting || now - library.asked_t < REPORT_MS)
		return;
	library.waiting = false;
	library.ask = true;
	library_failed("doesn't answer");
}

static void forget(void)
{
	library_forget();
	gpio_set(PINS.dn_int, 1);
	m_state = M_IDLE;
	have_late = pickup_fired = pickup_refused = false;
	fails = tries = pickup_fails = 0;
	told = told_nothing;
	stream_ended();
}

static void recover(uint32_t now, const char *why)
{
	forget();
	hub_t = now;
	if (count.resets >= RESETS_MAX) {
		hub_state = H_GAVE_UP;
		log_printf("ssp: %s, hub left off after %lu resets\n", why, count.resets);
		return;
	}
	log_printf("ssp: %s, resetting the hub\n", why);
	hub_state = H_GAP;
}

static void setup_start(uint32_t now)
{
	forget();
	hub_state = H_INIT;
	setup = OP_WHOAMI;
	fail_t = now - RETRY_MS;
}

static bool scanned_has(uint8_t sensor)
{
	return scanned & BIT(sensor);
}

static bool raise_streams(void)
{
	return tilt_wanted && (raise_here || pickup_refused);
}

static struct stream accel_stream(void)
{
	struct stream s = { .delay_ms = ACCEL_MS };
	s.on = scanned_has(SSP_ACCEL) &&
	       (accel_wanted || (!steps_off && !library.counts) || raise_streams());
	if (!s.on || accel_wanted)
		return s;
	if (raise_streams())
		s.latency_ms = RAISE_MS;
	else if (asleep) {
		s.delay_ms = ACCEL_ASLEEP_MS;
		s.latency_ms = hold_asleep_ms;
	} else
		s.latency_ms = STEPS_AWAKE_MS;
	return s;
}

static struct stream hr_stream(uint32_t now)
{
	return (struct stream){ .on = hr_wanted && !hr_refused && hr_powered &&
				      scanned_has(SSP_HRM_LIB) && now - hr_power_t >= HR_POWER_MS,
				.delay_ms = HR_MS };
}

static void hr_refuse(uint32_t now)
{
	hr_refused = true;
	hr_refused_t = now;
}

static bool hr_retries(void)
{
	return hr_wanted && hr_refused && hr_fails < HR_FAILS;
}

static bool same(const struct stream *a, const struct stream *b)
{
	return a->on == b->on &&
	       (!a->on || (a->delay_ms == b->delay_ms && a->latency_ms == b->latency_ms));
}

static bool pickup_wanted(void)
{
	return (tilt_wanted || off_wrist) && !raise_here && !pickup_refused;
}

static enum op choose(uint32_t now)
{
	if (hub_state == H_INIT)
		return now - fail_t >= (tries ? 5 : 0) ? setup : OP_NONE;
	if (hub_state != H_READY || (fails && now - fail_t < RETRY_MS))
		return OP_NONE;
	if (!(asleep && suspend_too) && told.suspended == 1)
		return OP_SUSPEND;
	if (told.asleep != (int)asleep)
		return OP_AP;
	struct stream a = accel_stream(), h = hr_stream(now);
	if (!same(&a, &told.accel))
		return OP_ACCEL;
	if (!same(&h, &told.heart_rate))
		return OP_HR;
	if (told.pickup && (pickup_fired || !pickup_wanted()))
		return OP_PICKUP;
	if (!told.pickup && pickup_wanted() && now - pickup_t >= REARM_MS)
		return OP_PICKUP;
	if (told.library && library.ask)
		return OP_REPORT;
	if (told.library ? !library_on() && !library.waiting : library_on())
		return OP_LIBRARY;
	if (told.suspended != (int)(asleep && suspend_too))
		return OP_SUSPEND;
	return OP_NONE;
}

static void put_stream(struct msg *m, uint8_t sensor, const struct stream *want,
		       const struct stream *have)
{
	uint8_t p[SSP_SENSOR_PARAMS];
	ssp_sensor_params(p, want->delay_ms, want->latency_ms,
			  want->latency_ms ? SSP_BATCH_WAKE : 0);
	m->cmd = !want->on ? SSP_SENSOR_REMOVE : have->on ? SSP_CHANGE_DELAY : SSP_SENSOR_ADD;
	m->len = (uint16_t)ssp_instruction(m->buf, sensor, p, want->on ? sizeof p : 4);
}

static void put_cal(struct msg *m, uint8_t cmd, const int16_t v[3])
{
	m->cmd = cmd;
	m->len = 6;
	for (int k = 0; k < 3; k++) {
		m->buf[2 * k] = (uint8_t)v[k];
		m->buf[2 * k + 1] = (uint8_t)((uint16_t)v[k] >> 8);
	}
}

static void compose(struct msg *m, enum op op, uint32_t now)
{
	/* The hub wants a compass matrix even without a magnetometer. */
	static const uint8_t matrix[27] = { 110, 85,  171, 71,  203, 195, 0,  67,  208,
					    56,  175, 244, 206, 213, 0,   92, 250, 0,
					    55,  48,  189, 252, 171, 243, 13, 45,  250 };
	static const uint8_t position[3] = { 7, 7, 0 };
	*m = (struct msg){ .op = op, .options = SSP_AP_WRITE };
	telling = told;
	switch (op) {
	case OP_WHOAMI:
		m->cmd = SSP_WHOAMI;
		m->options = SSP_AP_READ;
		m->len = 1;
		break;
	case OP_POSITION:
		m->cmd = SSP_SENSOR_POSITION;
		m->len = sizeof position;
		memcpy(m->buf, position, sizeof position);
		break;
	case OP_MATRIX:
		m->cmd = SSP_MAG_MATRIX;
		m->len = sizeof matrix;
		memcpy(m->buf, matrix, sizeof matrix);
		break;
	case OP_SCAN:
	case OP_FIRMWARE:
		m->cmd = op == OP_SCAN ? SSP_SENSOR_SCANNING : SSP_FIRMWARE_REV;
		m->options = SSP_AP_READ;
		m->len = 4;
		break;
	case OP_DUMP_CHECK:
		m->cmd = SSP_DUMP_CHECK;
		break;
	case OP_GYRO_CAL:
		put_cal(m, SSP_SET_GYRO_CAL, cal[0]);
		break;
	case OP_ACCEL_CAL:
		put_cal(m, SSP_SET_ACCEL_CAL, cal[1]);
		break;
	case OP_DUMPMODE:
		m->cmd = SSP_SET_DUMPMODE;
		break;
	case OP_AP:
		telling.asleep = asleep;
		m->cmd = asleep ? SSP_AP_SLEEP : SSP_AP_WAKEUP;
		break;
	case OP_SUSPEND:
		telling.suspended = asleep && suspend_too;
		m->cmd = telling.suspended ? SSP_AP_SUSPEND : SSP_AP_RESUME;
		break;
	case OP_ACCEL:
		telling.accel = accel_stream();
		put_stream(m, SSP_ACCEL, &telling.accel, &told.accel);
		break;
	case OP_HR:
		telling.heart_rate = hr_stream(now);
		put_stream(m, SSP_HRM_LIB, &telling.heart_rate, &told.heart_rate);
		break;
	case OP_PICKUP: {
		static const uint8_t none[2];
		telling.pickup = !told.pickup;
		m->cmd = telling.pickup ? SSP_LIBRARY_ADD : SSP_LIBRARY_REMOVE;
		m->len = (uint16_t)ssp_instruction(m->buf, SSP_LIB_MOTION, none, sizeof none);
		break;
	}
	case OP_REPORT: {
		static const uint8_t read_now[] = { SSP_LIB_STEPS, 1, 0 };
		m->cmd = SSP_LIBRARY_DATA;
		m->len = sizeof read_now;
		memcpy(m->buf, read_now, sizeof read_now);
		/* The answer can be here before the hub's acknowledgement is seen. */
		library.ask = false;
		library.waiting = true;
		library.asked_t = now;
		break;
	}
	case OP_LIBRARY: {
		/* The height, weight and gender that the stock firmware sends. */
		static const uint8_t start[] = { SSP_LIB_STEPS, 170, 60, 1 };
		static const uint8_t stop[] = { SSP_LIB_STEPS, 0, 0, 0 };
		telling.library = !told.library;
		m->cmd = telling.library ? SSP_LIBRARY_ADD : SSP_LIBRARY_REMOVE;
		m->len = sizeof start;
		memcpy(m->buf, telling.library ? start : stop, sizeof start);
		break;
	}
	case OP_NONE:
		break;
	}
}

static uint32_t reply32(void)
{
	return cur.buf[0] | (uint32_t)cur.buf[1] << 8 | (uint32_t)cur.buf[2] << 16 |
	       (uint32_t)cur.buf[3] << 24;
}

static void setup_done(bool ok, uint32_t now)
{
	if (setup == OP_WHOAMI && (!ok || cur.buf[0] != SSP_DEVICE_ID)) {
		log_printf("ssp: no hub (%s, id %02x)\n", ok ? "answered" : "no answer",
			   cur.buf[0]);
		fail_t = now;
		if (++tries >= 3)
			recover(now, "hub not found");
		return;
	}
	if (setup == OP_SCAN) {
		scanned = ok ? reply32() : 0;
		if (!scanned) {
			recover(now, "no sensors found");
			return;
		}
		log_printf("ssp: hub up %lu ms after its reset, sensors %06lx\n", now - reset_t,
			   scanned);
	} else if (setup == OP_FIRMWARE && ok) {
		firmware = reply32();
		log_printf("ssp: hub firmware %lu\n", firmware);
	} else if (!ok) {
		log_printf("ssp: setup command %02x not taken\n", cur.cmd);
	}
	tries = 0;
	if (++setup == OP_SETUP_END)
		hub_state = H_READY;
}

static void finish(bool ok, uint32_t now)
{
	m_state = M_IDLE;
	if (ok) {
		count.sent++;
		fails = 0;
	} else {
		count.timeouts++;
		if (!(cur.op == OP_HR && telling.heart_rate.on && hr_fails))
			fails++;
		fail_t = now;
		log_printf("ssp: command %02x timed out, dn_ack %u up_int %u\n", cur.cmd,
			   gpio_get(PINS.dn_ack), gpio_get(PINS.up_int));
	}
	if (hub_state == H_INIT) {
		setup_done(ok, now);
		return;
	}
	if (hub_state != H_READY)
		return;
	if (!ok) {
		if (cur.op == OP_PICKUP && telling.pickup) {
			if (++pickup_fails >= PICKUP_FAILS) {
				log_printf("ssp: pick-up library not taken, raise from samples\n");
				pickup_refused = true;
			}
		} else if (cur.op == OP_HR && telling.heart_rate.on) {
			hr_fails++;
			hr_refuse(now);
		} else if (cur.op == OP_LIBRARY && telling.library) {
			library_failed("not taken");
		} else if (cur.op == OP_REPORT && library.waiting) {
			library.waiting = false;
			library.ask = true;
			library_failed("not taken");
		}
		if (fails >= FAILS_MAX)
			recover(now, "no answers");
		return;
	}
	if (cur.op == OP_HR)
		hr_fails = 0;
	if (cur.op == OP_PICKUP) {
		pickup_t = now;
		pickup_fired = false;
		pickup_fails = 0;
	}
	if (cur.op == OP_ACCEL && !telling.accel.on)
		stream_ended();
	told = telling;
	if (cur.op == OP_LIBRARY) {
		library_stopped();
		library.ask = told.library;
		library.report_t = now;
	}
}

static void give_up(uint32_t now)
{
	/* The hub may still ask for its payload. */
	if (m_state == M_REPLY || m_state == M_SENT) {
		late = cur;
		have_late = cur.len && !cur_served;
	}
	gpio_set(PINS.dn_int, 1);
	finish(false, now);
}

static void feed(const int16_t v[3], uint32_t period_us)
{
	int16_t out[RESAMPLE_MAX][3];
	unsigned n = resample_feed(&resampler, v, period_us, out);
	for (unsigned k = 0; k < n; k++) {
		unsigned steps = pedometer_feed(&pedo, out[k]);
		if (!library.counts)
			steps_counted += steps;
	}
}

static void accel_sample(const struct ssp_event *e)
{
	int16_t v[3];
	ssp_accel_mg(e->data, v);
	count.samples++;
	memcpy(accel_v, v, sizeof v);
	have_accel = true;
	/* The hub's time can start over with a frame. */
	int32_t dt = have_sample ? (int32_t)(e->time_ms - sample_t) : 0;
	bool gap = dt > GAP_MS;
	if (gap) {
		count.gaps++;
		pedometer_gap(&pedo, (uint32_t)dt);
	}
	if (gap || !have_sample)
		resample_reset(&resampler);
	if (!steps_off)
		feed(v, (dt > 0 && !gap ? (uint32_t)dt : told.accel.delay_ms) * 1000);
	if (raise_streams()) {
		float a[3];
		for (int k = 0; k < 3; k++)
			a[k] = v[k] * 9.8f / 1000;
		for (unsigned n = dt > 0 && !gap ? raise_repeats(dt) : 1; n; n--)
			if (raise_feed(&raise, a, false) == RAISE_UP) {
				count.raises++;
				tilt = true;
			}
	}
	sample_t = e->time_ms;
	have_sample = true;
}

static void hr_sample(const struct ssp_event *e)
{
	int bpm = ssp_hrm_bpm(e->data);
	count.heart_rates++;
	if (!hr_wanted || bpm < BPM_MIN || bpm > BPM_MAX)
		return;
	heart_bpm = (uint32_t)bpm;
	heart_readings++;
}

static void on_packet(const struct ssp_packet *packet, void *ctx)
{
	if (packet->library == SSP_LIB_STEPS)
		library_report(packet, time_ms());
	if (packet->library != SSP_LIB_MOTION)
		return;
	pickup_fired = true;
	if (pickup_wanted()) {
		count.pickups++;
		tilt = true;
	}
}

static bool debug_noise(const struct ssp_event *event)
{
	static const char *const starts[] = { "RM ", "PD", "Step=" };
	for (unsigned i = 0; i < ARRAY_SIZE(starts); i++) {
		size_t len = strlen(starts[i]);
		if (event->len >= len && !memcmp(event->data, starts[i], len))
			return true;
	}
	return false;
}

static void on_event(const struct ssp_event *e, void *ctx)
{
	switch (e->inst) {
	case SSP_INST_BYPASS:
		if (e->sensor == SSP_ACCEL)
			accel_sample(e);
		else if (e->sensor == SSP_HRM_LIB)
			hr_sample(e);
		break;
	case SSP_INST_LIBRARY:
		ssp_lib_parse(e->data, e->len, on_packet, NULL);
		break;
	case SSP_INST_DEBUG:
		if (debug_noise(e))
			break;
		if (debug_lines++ < DEBUG_LINES)
			log_printf("ssp: hub says %.*s\n", (int)e->len, (const char *)e->data);
		break;
	case SSP_INST_RESET:
		*(bool *)ctx = true;
		break;
	default:
		break;
	}
}

static bool read_frame(unsigned len, bool *restarted)
{
	unsigned have = 0;
	bool ok = true;
	gpio_set(PINS.cs, 0);
	while (len) {
		unsigned k = len < sizeof frame - have ? len : sizeof frame - have;
		if (spi_xfer(PINS.spi, NULL, frame + have, k)) {
			ok = false;
			break;
		}
		len -= k;
		have += k;
		unsigned used = ok ? ssp_parse(frame, have, on_event, restarted) : have;
		have -= used;
		memmove(frame, frame + used, have);
		if (have == sizeof frame || (have && !len)) {
			if (count.bad < 10)
				log_printf("ssp: bad frame from %02x %02x, %u bytes left\n",
					   frame[0], frame[1], have + len);
			ok = false;
			have = 0;
		}
	}
	gpio_set(PINS.cs, 1);
	return ok;
}

static void data_frame(uint16_t len, uint32_t now)
{
	if (!len || len > FRAME_MAX) {
		if (count.bad++ < 10)
			log_printf("ssp: frame of %u bytes not read\n", len);
		return;
	}
	bool restarted = false;
	count.frames++;
	if (!read_frame(len, &restarted))
		count.bad++;
	if (!restarted)
		return;
	if (hub_state == H_INIT || hub_state == H_READY) {
		count.restarts++;
		log_printf("ssp: hub started over\n");
	}
	setup_start(now);
}

static bool payload(struct msg *m)
{
	bool rd = (m->options & SSP_DIR_MASK) == SSP_AP_READ;
	return !transfer(rd ? NULL : m->buf, rd ? m->buf : NULL, m->len);
}

static unsigned drain(void)
{
	unsigned drained = 0;
	while (drained < DRAIN_MAX && !gpio_get(PINS.up_int) && !transfer(NULL, frame, DRAIN_PIECE))
		drained += DRAIN_PIECE;
	return drained;
}

static void serve(uint32_t now)
{
	uint8_t head[SSP_HEAD];
	uint16_t options, len;
	delay_us(turnaround_us);
	if (transfer(NULL, head, sizeof head)) {
		count.bad++;
		return;
	}
	ssp_head(head, &options, &len);
	delay_us(turnaround_us);
	if ((options & SSP_DIR_MASK) == SSP_HUB_WRITE) {
		data_frame(len, now);
	} else if (len && have_late && options == late.options) {
		payload(&late);
		have_late = false;
	} else if (len && (m_state == M_SENT || m_state == M_REPLY) && cur.len && !cur_served &&
		   options == cur.options) {
		cur_served = payload(&cur);
		if (cur_served && m_state == M_REPLY)
			finish(true, now);
	} else {
		unsigned drained = drain();
		if (count.bad++ < 10)
			log_printf("ssp: stray head %04x, %u bytes, %u drained\n", options, len,
				   drained);
	}
}

static bool wait_ack(unsigned level)
{
	uint32_t t0 = time_us();
	while (gpio_get(PINS.dn_ack) != level)
		if (time_us() - t0 > SPIN_US)
			return false;
	return true;
}

static bool ack_low(uint32_t now)
{
	uint8_t header[SSP_HEADER];
	if (!wait_ack(0))
		return false;
	ssp_header(header, cur.cmd, cur.len, cur.options);
	if (transfer(header, NULL, sizeof header)) {
		give_up(now);
		return false;
	}
	gpio_set(PINS.dn_int, 1);
	have_late = false;
	m_state = M_SENT;
	m_t = now;
	return true;
}

static void message_on(uint32_t now)
{
	if (m_state == M_ASK && !ack_low(now)) {
		if (m_state == M_ASK && now - m_t >= READY_MS)
			give_up(now);
		return;
	}
	if (m_state == M_SENT) {
		if (!wait_ack(1)) {
			if (now - m_t >= READY_MS)
				give_up(now);
			return;
		}
		m_state = M_REPLY;
		m_t = now;
		if (!cur.len || cur_served)
			finish(true, now);
		return;
	}
	if (m_state == M_REPLY && now - m_t >= REPLY_MS)
		give_up(now);
}

static void message_side(uint32_t now)
{
	if (m_state == M_IDLE) {
		enum op op = choose(now);
		if (op == OP_NONE)
			return;
		compose(&cur, op, now);
		cur_served = false;
		gpio_set(PINS.dn_int, 0);
		m_state = M_ASK;
		m_t = now;
	}
	message_on(now);
}

/* The line can stay low without another edge. */
static void up_side(uint32_t now)
{
	if (hub_state < H_BOOT || hub_state == H_GAVE_UP) {
		served = edges;
		low = false;
		return;
	}
	for (unsigned k = 0; k < 8 && served != edges; k++) {
		served++;
		low = low_served = false;
		serve(now);
	}
	if (gpio_get(PINS.up_int)) {
		low = low_served = false;
	} else if (!low) {
		low = true;
		low_t = now;
	} else if (!low_served && now - low_t >= STUCK_MS) {
		low_served = true;
		count.stuck++;
		serve(now);
	}
}

static void hub_side(uint32_t now)
{
	uint32_t gone = now - hub_t;
	if (hub_state == H_GAP && now - reset_t >= RESET_GAP_MS) {
		reset_low(now);
	} else if (hub_state == H_RESET && gone >= RESET_LOW_MS) {
		gpio_set(PINS.reset, 1);
		reset_t = hub_t = now;
		hub_state = H_BOOT;
	} else if (hub_state == H_BOOT && gone >= BOOT_MS) {
		setup_start(now);
	}
}

static bool hr_on_due(void)
{
	return hr_wanted && !hr_refused && !hr_powered && hub_state == H_READY;
}

static bool hr_off_due(void)
{
	return (!hr_wanted || hr_refused) && hr_powered && !told.heart_rate.on &&
	       !(m_state != M_IDLE && cur.op == OP_HR);
}

static void hr_side(uint32_t now)
{
	if (hr_retries() && now - hr_refused_t >= HR_RETRY_MS)
		hr_refused = false;
	if (hr_on_due()) {
		if (regulator_enable(PINS.ldo, PINS.ldo_uv)) {
			if (!hr_supply_failed)
				log_printf("ssp: heart rate supply not on\n");
			hr_supply_failed = true;
			regulator_disable(PINS.ldo);
			hr_refuse(now);
			return;
		}
		hr_supply_failed = false;
		hr_powered = true;
		hr_power_t = now;
	} else if (hr_off_due()) {
		regulator_disable(PINS.ldo);
		hr_powered = false;
	}
}

static uint32_t left(uint32_t t, uint32_t ms, uint32_t now)
{
	return now - t >= ms ? 0 : ms - (now - t);
}

static uint32_t next_ms(uint32_t now)
{
	uint32_t next = UINT32_MAX;
#define DUE(cond, ms)                                 \
	if (cond) {                                   \
		uint32_t due_ms = ms;                 \
		next = due_ms < next ? due_ms : next; \
	}
	DUE(served != edges, 0);
	DUE(low && !low_served, left(low_t, STUCK_MS, now));
	DUE(m_state == M_ASK || m_state == M_SENT, POLL_MS);
	DUE(m_state == M_REPLY, left(m_t, REPLY_MS, now));
	DUE(hub_state == H_GAP, left(reset_t, RESET_GAP_MS, now));
	DUE(hub_state == H_RESET, left(hub_t, RESET_LOW_MS, now));
	DUE(hub_state == H_BOOT, left(hub_t, BOOT_MS, now));
	DUE(m_state == M_IDLE && hub_state == H_INIT, tries ? 5 : 0);
	DUE(m_state == M_IDLE && hub_state == H_READY && fails && left(fail_t, RETRY_MS, now),
	    left(fail_t, RETRY_MS, now));
	DUE(m_state == M_IDLE && choose(now) != OP_NONE, 0);
	DUE(hr_on_due() || hr_off_due(), 0);
	DUE(hr_retries(), left(hr_refused_t, HR_RETRY_MS, now));
	DUE(hr_wanted && hr_powered && !told.heart_rate.on && left(hr_power_t, HR_POWER_MS, now),
	    left(hr_power_t, HR_POWER_MS, now));
	DUE(hub_state == H_READY && pickup_wanted() && !told.pickup &&
		    left(pickup_t, REARM_MS, now),
	    left(pickup_t, REARM_MS, now));
	DUE(library.waiting, left(library.asked_t, REPORT_MS, now));
#undef DUE
	return next;
}

static void step(uint32_t now)
{
	if (!started)
		return;
	up_side(now);
	hub_side(now);
	hr_side(now);
	library_side(now);
	message_side(now);
	up_side(now);
	if (!task_added)
		return;
	uint32_t next = next_ms(now);
	if (next == UINT32_MAX)
		sched_cancel(&task);
	else
		sched_after(&task, now, next);
}

static bool task_run(uint32_t now)
{
	step(now);
	sched_unpost(&task);
	return served != edges;
}

static void read_cal(const char *path, int16_t v[3])
{
	uint8_t buf[12];
	int n = storage_read_file("csa", path, buf, sizeof buf);
	if (n < 0 || !ssp_cal_parse(buf, (unsigned)n, v))
		log_printf("ssp: no %s\n", path);
	else
		log_printf("ssp: %s %d %d %d\n", path, v[0], v[1], v[2]);
}

static bool ssp_init(void)
{
	/* Still on after a reset during a measurement. */
	regulator_disable(PINS.ldo);
	gpio_set(PINS.reset, 0);
	gpio_config(PINS.reset, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_set(PINS.dn_int, 1);
	gpio_config(PINS.dn_int, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_set(PINS.cs, 1);
	gpio_config(PINS.cs, 0, GPIO_OUTPUT, GPIO_PULL_UP, 8);
	gpio_config(PINS.dn_ack, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_config(PINS.up_int, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	uint32_t now = time_ms();
	const uint8_t spi_pins[3] = { PINS.gpio + 3, PINS.gpio + 2, PINS.gpio };
	if (spi_init(PINS.spi, spi_pins, PINS.func, 1, SPI_HZ)) {
		log_printf("ssp: no spi\n");
		return false;
	}
	read_cal("/sensor/gyro_cal_data", cal[0]);
	read_cal("/sensor/accel_cal_data", cal[1]);
	raise_init(&raise);
	pedometer_init(&pedo);
	told = told_nothing;
	reset_low(now);
	gpio_irq_config(PINS.up_int, GPIO_IRQ_EDGE_FALLING, up_int_irq);
	gpio_irq_enable(PINS.up_int);
	if (PINS.mpm)
		wake_pin_set(PINS.mpm, WAKE_PIN_LOW);
	task.name = "ssp";
	task.run = task_run;
	task_added = sched_add(&task);
	started = true;
	step(time_ms());
	return true;
}

static void ssp_poll(void)
{
	step(time_ms());
}

static uint32_t ssp_steps(void)
{
	return steps_counted;
}

static void ssp_flush_steps(void)
{
	library_request();
	wake();
}

static bool ssp_holds_steps(void)
{
	return asleep && library.counts;
}

static uint32_t ssp_late_steps(void)
{
	return steps_late;
}

static bool ssp_tilted(void)
{
	bool t = tilt;
	tilt = false;
	return t;
}

static bool ssp_tilt_set_enabled(bool enabled)
{
	if (enabled != tilt_wanted) {
		tilt_wanted = enabled;
		tilt = false;
		raise_init(&raise);
		wake();
	}
	return true;
}

static void ssp_accel_set_enabled(bool enabled)
{
	if (enabled == accel_wanted)
		return;
	accel_wanted = enabled;
	have_accel = false;
	wake();
}

static bool ssp_accel(int16_t v[3])
{
	if (!accel_wanted || !have_accel)
		return false;
	memcpy(v, accel_v, sizeof accel_v);
	have_accel = false;
	return true;
}

static void ssp_heart_rate_set_enabled(bool enabled)
{
	if (enabled == hr_wanted)
		return;
	hr_wanted = enabled;
	hr_refused = false;
	hr_fails = 0;
	heart_bpm = HUB_NONE;
	heart_readings = 0;
	wake();
}

static uint32_t ssp_heart_rate(uint8_t *status, unsigned *readings)
{
	if (status)
		*status = heart_readings ? 3 : 0;
	if (readings)
		*readings = heart_readings;
	return heart_bpm;
}

static bool ssp_can_power_collapse(void)
{
	if (!started || hub_state == H_GAVE_UP)
		return true;
	return hub_state == H_READY && m_state == M_IDLE && served == edges &&
	       (gpio_get(PINS.up_int) || low_served) && choose(time_ms()) == OP_NONE;
}

static void ssp_asleep(bool on)
{
	asleep = on;
	if (on)
		library.behind = true;
	else
		library_request();
	step(time_ms());
}

static void ssp_device_changed(struct device_state now, struct device_state was)
{
	off_wrist = now.wrist >= OFF_WRIST_IDLE;
	if (now.awake != was.awake)
		ssp_asleep(!now.awake);
	else if (now.wrist != was.wrist)
		wake();
}

static void ssp_power_down(bool down)
{
	steps_off = down;
	library_request();
	wake();
}

/* smd off: raise from samples here; steps_wm: bytes held asleep; mask: tell of the suspend;
 * steps_library: the hub counts the steps. */
static int ssp_option(const char *name, uint32_t v)
{
	if (!strcmp(name, "steps_threshold"))
		pedo.threshold_mg = (uint16_t)v;
	else if (!strcmp(name, "steps_wm") && v >= SAMPLE_BYTES && v <= FRAME_MAX) {
		uint32_t samples = v / SAMPLE_BYTES;
		hold_asleep_ms =
			(samples < ACCEL_HOLD_MAX ? samples : ACCEL_HOLD_MAX) * ACCEL_ASLEEP_MS;
	} else if (!strcmp(name, "smd")) {
		raise_here = !v;
		pickup_refused = false;
		pickup_fails = 0;
	} else if (!strcmp(name, "mask"))
		suspend_too = v;
	else if (!strcmp(name, "turnaround"))
		turnaround_us = v;
	else if (!strcmp(name, "steps_library")) {
		library.wanted = v;
		library.refused = false;
		library.fails = 0;
		library_request();
	} else
		return -EINVAL;
	wake();
	return 0;
}

static void ssp_power_off(void)
{
	regulator_disable(PINS.ldo);
	if (!started || hub_state != H_READY)
		return;
	uint32_t t0 = time_ms();
	if (library.counts)
		library_request();
	while (library.counts && (library.ask || library.waiting) && hub_state == H_READY &&
	       time_ms() - t0 < REPORT_OFF_MS) {
		up_side(time_ms());
		message_side(time_ms());
	}
	t0 = time_ms();
	while (m_state != M_IDLE && time_ms() - t0 < 50) {
		up_side(time_ms());
		message_on(time_ms());
	}
	if (m_state == M_ASK || m_state == M_SENT || hub_state != H_READY)
		return;
	hub_state = H_OFF;
	cur = (struct msg){ .op = OP_NONE, .cmd = SSP_AP_SHUTDOWN, .options = SSP_AP_WRITE };
	gpio_set(PINS.dn_int, 0);
	m_state = M_ASK;
	for (t0 = time_ms(); m_state == M_ASK && !ack_low(t0) && time_ms() - t0 < 50;)
		;
	gpio_set(PINS.dn_int, 1);
}

static void ssp_status(say_fn say)
{
	static const char *const states[] = { "off",      "waiting to reset", "in reset",
					      "starting", "setting up",       "ready",
					      "given up" };
	static const char *const msgs[] = { "idle", "asking", "sent", "waiting for an answer" };
	say("ssp: %s, firmware %lu, sensors %06lx, message %s (%02x), lines dn_int %u dn_ack %u up_int %u\n",
	    states[hub_state], firmware, scanned, msgs[m_state], cur.cmd, gpio_get(PINS.dn_int),
	    gpio_get(PINS.dn_ack), gpio_get(PINS.up_int));
	say("ssp: %lu irqs, %lu sent, %lu timeouts, %lu frames, %lu bad, %lu missed edges, %lu resets, %lu restarts\n",
	    edges, count.sent, count.timeouts, count.frames, count.bad, count.stuck, count.resets,
	    count.restarts);
	say("ssp: accel %s every %lu ms held %lu ms, %lu samples, %lu gaps, last %d %d %d mg at %lu\n",
	    told.accel.on ? "on" : "off", told.accel.delay_ms, told.accel.latency_ms, count.samples,
	    count.gaps, accel_v[0], accel_v[1], accel_v[2], sample_t);
	say("ssp: told asleep %d suspended %d, mask %s, steps held %lu ms asleep\n", told.asleep,
	    told.suspended, suspend_too ? "on" : "off", hold_asleep_ms);
	say("ssp: steps %lu by %s, %lu rejected, %lu reports; tilt %s by %s, %lu pick-ups, %lu raises\n",
	    steps_counted, library.counts ? "the hub" : "samples", pedo.rejected, count.reports,
	    tilt_wanted ? "on" : "off", raise_here || pickup_refused ? "samples" : "the hub",
	    count.pickups, count.raises);
	say("ssp: heart rate %s, supply %s, %lu samples, %u readings, %ld bpm\n",
	    hr_refused         ? "refused" :
	    told.heart_rate.on ? "on" :
				 "off",
	    hr_powered ? "on" : "off", count.heart_rates, heart_readings, (long)(int32_t)heart_bpm);
}

const struct hub_driver hub_ssp = {
	.init = ssp_init,
	.poll = ssp_poll,
	.get_steps = ssp_steps,
	.flush_steps = ssp_flush_steps,
	.is_holding_steps = ssp_holds_steps,
	.get_late_steps = ssp_late_steps,
	.heart_rate_set_enabled = ssp_heart_rate_set_enabled,
	.get_heart_rate = ssp_heart_rate,
	.take_tilt = ssp_tilted,
	.tilt_set_enabled = ssp_tilt_set_enabled,
	.accel_set_enabled = ssp_accel_set_enabled,
	.take_accel = ssp_accel,
	.can_power_collapse = ssp_can_power_collapse,
	.device_changed = ssp_device_changed,
	.option = ssp_option,
	.power_down = ssp_power_down,
	.power_off = ssp_power_off,
	.status = ssp_status,
};
