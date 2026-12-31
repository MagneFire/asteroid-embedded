/* Sensor hub: an STM32 that owns every motion, pressure and heart rate
 * sensor, on BLSP1 UART1 at 115200 8N1 without flow control. Frames are
 * HDLC-like: 0x7d/0x7e escaped as 0x7d, c ^ 0x20, a CRC-16/X.25 sent low
 * byte first, then a single 0x7e. The payload starts with a channel byte:
 * channel 0 carries [0, type, cmd], channel 1 [1, type, tag, cmd], with
 * type 0 a request, 1 its response and 2 an event. Its BOOT0/BOOT1 pins
 * select the ROM bootloader on reset, so they are held low throughout.
 * After the handshake the MCU only sends while gpio 108 says the AP is
 * awake: otherwise it raises gpio 65 and waits about 150 ms for 108, then
 * drops the message. 108 therefore goes low only while the cluster is off,
 * with gpio 65 (MPM pin 29) as a wake-up source, and the cluster stays on
 * while 65 is high and for a while after, until the message is in. The
 * sensors only start with their calibration set, which comes from the
 * nvdata partition: the accelerometer offsets as three int16 and the
 * pressure offset as text. The MCU is then given the time in UTC
 * milliseconds and its step counter started. While the AP sleeps the
 * count is held back until 4000 steps; a flush of the motion health
 * sensor, not of the counter, sends it when the screen turns on. Heart
 * rate runs on request: the MCU sends the rate in bpm with an accuracy
 * status. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "hub.h"
#include "sensors/floors.h"
#include "storage/storage.h"

#define UART            (board->hub_pins.uart)
#define GPIO_UART       (board->hub_pins.gpio)
#define FUNC_UART       (board->hub_pins.func)
#define GPIO_WAKE_MCU   (board->hub_pins.wake_mcu)
#define GPIO_MCU_WAKE   (board->hub_pins.mcu_wake)
#define GPIO_RESET      (board->hub_pins.reset)
#define GPIO_BOOT1      (board->hub_pins.boot1)
#define GPIO_AP_STATUS  (board->hub_pins.ap_status)
#define GPIO_BOOT0      (board->hub_pins.boot0)
#define GPIO_MCU_STATUS (board->hub_pins.mcu_status)

#define RESET_MS         20
#define BOOT_MS          500
#define REPLY_MS         1000
#define TRIES            5
#define MPM_PIN_MCU_WAKE (board->hub_pins.mpm)
#define WAKE_HOLD_MS     300
#define MCU_WAKE_MS      30

enum {
	CH_CONTROL,
	CH_SERVICE,
	CH_LOG = 4
};

enum {
	T_REQUEST,
	T_RESPONSE,
	T_EVENT
};

#define TAG_TIME            0x0c
#define TAG_ACCEL           0x10
#define TAG_VERSION         0x0f
#define TAG_STEPS           0x30
#define TAG_HEART_RATE      0x32
#define TAG_WRIST_TILT      0x33
#define TAG_PRESSURE        0x16
#define TAG_HEALTH          0x40
#define CMD_ACTIVATE        0x00
#define CMD_DEACTIVATE      0x01
#define CMD_SET_TIME        0x01
#define CMD_SET_DELAY       0x02
#define CMD_BATCH           0x03
#define CMD_FLUSH           0x04
#define CMD_PARAMETER       0x13
#define TILT_PERIOD_MS      10
#define HEART_RATE_DELAY_MS 200
#define ACCEL_DELAY_MS      100
#define CMD_EVENT           0x10

/* A refused or unsent accelerometer change is sent again this often. */
#define ACCEL_RETRY_MS 1000

enum state {
	S_OFF,
	S_BOOT,
	S_VERSION,
	S_HANDSHAKE,
	S_PARAMETER,
	S_TILT,
	S_TILT_BATCH,
	S_TIME,
	S_STEPS,
	S_READY,
	S_FAILED
};

static enum state state;
static uint32_t state_t;
static unsigned tries;
static uint8_t rx_buf[1100];
static unsigned rx_len;
static bool rx_esc;
static uint32_t frames, bad_frames;
static char version[49];
static bool tilted;
static unsigned parameter;
static uint32_t wake_t, mcu_wakes;

/* Tag, then up to 6 bytes of value: accelerometer, pressure, a fixed 5
 * for tag 0x17, gyro. */
static uint8_t parameters[][8] = {
	{ 0x10, 6 },
	{ 0x16, 4 },
	{ 0x17, 4, 5 },
	{ 0x11, 4 },
};
static uint32_t tilts;
static uint32_t steps = HUB_NONE, heart_rate = HUB_NONE;
static uint8_t heart_status;
static unsigned heart_readings;
static bool heart_on;
/* accel_on is what the MCU was last told and took, accel_want what the
 * firmware asks for; they differ until a change goes through. */
static bool accel_on, accel_want, accel_new;
static uint32_t accel_t;

static void accel_apply(void);
static int16_t accel[3];

static void time_request(uint8_t *m)
{
	uint64_t ms = (uint64_t)rtc_read() * 1000;
	m[0] = CH_SERVICE;
	m[1] = T_REQUEST;
	m[2] = TAG_TIME;
	m[3] = CMD_SET_TIME;
	memcpy(m + 4, &ms, sizeof ms);
}

static uint16_t crc16(const uint8_t *p, unsigned n)
{
	uint16_t c = 0xffff;
	while (n--) {
		c ^= *p++;
		for (int i = 0; i < 8; i++)
			c = c & 1 ? (c >> 1) ^ 0x8408 : c >> 1;
	}
	return c;
}

static unsigned escape(uint8_t *out, uint8_t c)
{
	if (c == 0x7d || c == 0x7e) {
		out[0] = 0x7d;
		out[1] = c ^ 0x20;
		return 2;
	}
	out[0] = c;
	return 1;
}

static int send(const uint8_t *p, unsigned n)
{
	uint8_t buf[2 * 36 + 5];
	if (n > 36)
		return -EINVAL;
	uint16_t c = crc16(p, n) ^ 0xffff;
	unsigned k = 0;
	for (unsigned i = 0; i < n; i++)
		k += escape(buf + k, p[i]);
	k += escape(buf + k, (uint8_t)c);
	k += escape(buf + k, (uint8_t)(c >> 8));
	buf[k++] = 0x7e;
	return uart_write(UART, buf, k);
}

static void enter(enum state s)
{
	state = s;
	state_t = time_ms();
	tries = 0;
}

static void load_calibration(void)
{
	static struct ext4 fs;
	struct ext4_inode in;
	uint32_t first, count;
	char text[16] = { 0 };
	int16_t acc[3] = { 0, 0, 0 };
	if ((!emmc_part_get_count() && emmc_part_scan()) ||
	    emmc_part_find("nvdata", &first, &count) ||
	    ext4_open_lba(&fs, "nvdata", first, count)) {
		log_printf("hub: no nvdata, sensors uncalibrated\n");
		return;
	}
	if (!ext4_lookup(&fs, "/accclibration", &in) &&
	    ext4_read(&fs, &in, 0, acc, sizeof acc) == sizeof acc && acc[0] >= -312 &&
	    acc[0] <= 312 && acc[1] >= -312 && acc[1] <= 312 && acc[2] >= -312 && acc[2] <= 312)
		memcpy(&parameters[0][2], acc, sizeof acc);
	else
		acc[0] = acc[1] = acc[2] = 0;
	if (!ext4_lookup(&fs, "/BARO", &in) && ext4_read(&fs, &in, 0, text, sizeof text - 1) > 0) {
		int32_t baro = text[0] == '-' ? -(int32_t)strtoul(text + 1, NULL, 10) :
						(int32_t)strtoul(text, NULL, 10);
		if (baro > -499 && baro < 500)
			memcpy(&parameters[1][2], &baro, sizeof baro);
	}
	log_printf("hub: calibration accel %d %d %d\n", acc[0], acc[1], acc[2]);
}

static void request(void)
{
	static const uint8_t version_req[] = { CH_SERVICE, T_REQUEST, TAG_VERSION, 0 };
	static const uint8_t handshake[] = { CH_CONTROL, T_REQUEST, 0 };
	static const uint8_t tilt_on[] = { CH_SERVICE, T_REQUEST, TAG_WRIST_TILT, CMD_ACTIVATE };
	static const uint8_t tilt_batch[] = { CH_SERVICE,
					      T_REQUEST,
					      TAG_WRIST_TILT,
					      CMD_BATCH,
					      TILT_PERIOD_MS,
					      0,
					      0,
					      0,
					      0,
					      0,
					      0,
					      0,
					      0,
					      0,
					      0,
					      0 };
	if (state == S_VERSION)
		send(version_req, sizeof version_req);
	else if (state == S_HANDSHAKE)
		send(handshake, sizeof handshake);
	else if (state == S_PARAMETER) {
		uint8_t m[4 + 6] = { CH_SERVICE, T_REQUEST, parameters[parameter][0],
				     CMD_PARAMETER };
		memcpy(m + 4, &parameters[parameter][2], parameters[parameter][1]);
		send(m, 4 + parameters[parameter][1]);
	} else if (state == S_TILT)
		send(tilt_on, sizeof tilt_on);
	else if (state == S_TILT_BATCH)
		send(tilt_batch, sizeof tilt_batch);
	else if (state == S_TIME) {
		uint8_t m[12];
		time_request(m);
		send(m, sizeof m);
	} else {
		static const uint8_t steps_on[] = { CH_SERVICE, T_REQUEST, TAG_STEPS,
						    CMD_ACTIVATE };
		send(steps_on, sizeof steps_on);
	}
	tries++;
	state_t = time_ms();
}

static void dump(const char *what, const uint8_t *p, unsigned n)
{
	char hex[3 * 16 + 1];
	unsigned k = 0;
	for (unsigned i = 0; i < n && i < 16; i++)
		k += (unsigned)snprintf(hex + k, sizeof hex - k, " %02x", p[i]);
	hex[k] = 0;
	log_printf("hub: %s %u bytes:%s%s\n", what, n, hex, n > 16 ? " ..." : "");
}

/* The barometer for floors, read by the MCU every PRESSURE_S and kept in
 * its FIFO without a time, which a flush empties; with a batch count over
 * the FIFO's 50 it never sends on its own. Past 50 it overwrites the
 * oldest and its ring goes wrong, so it is started again after every
 * flush, which also gives the time of each reading. The steps come from
 * motion health: a record a minute while the AP sleeps, with the time
 * and the steps that minute, every 5 s while awake for the minute so
 * far. Reading the clock once when started, it is started again with the
 * time. Each request waits for its reply, as the MCU takes the next only
 * then. */
#define PRESSURE_S     15
#define PRESSURE_FIFO  50
#define PRESSURE_ASK_S 60
/* The replies wake the watch: asleep, a flush only once the FIFO is old
 * enough that the floors task's next wake, FLOORS_KEEP_MS on, could find
 * its 50 readings run over. */
#define PRESSURE_ASLEEP_S (PRESSURE_FIFO * PRESSURE_S - FLOORS_KEEP_MS / 1000 - 30)
#define PRESSURE_BATCH    255
#define HEALTH_MS         5000
#define HEALTH_WAIT_S     300
#define KEPT              64
#define MINUTES           32

struct request {
	uint8_t msg[36], len;
};
static struct request requests[32];
static unsigned req_head, req_tail;
static bool req_sent, mcu_waking;
/* A flush's answer is followed by its data: the next request waits for
 * that many event frames too. */
static unsigned req_events;
static uint32_t req_t, req_drops, mcu_waking_t;

/* Every request goes through here, as the MCU takes one only after its
 * answer to the one before. A flush already waiting does for another. */
static bool ask_raw(const uint8_t *m, unsigned n)
{
	for (unsigned i = req_tail + req_sent; n >= 4 && m[3] == CMD_FLUSH && i != req_head; i++)
		if (!memcmp(requests[i % ARRAY_SIZE(requests)].msg, m, 4))
			return true;
	if (req_head - req_tail == ARRAY_SIZE(requests) || n > sizeof requests[0].msg) {
		req_drops++;
		return false;
	}
	struct request *r = &requests[req_head++ % ARRAY_SIZE(requests)];
	memset(r->msg, 0, sizeof r->msg);
	memcpy(r->msg, m, n);
	r->len = (uint8_t)n;
	return true;
}

static bool asked(uint8_t tag, uint8_t cmd)
{
	for (unsigned i = req_tail; i != req_head; i++) {
		const uint8_t *m = requests[i % ARRAY_SIZE(requests)].msg;
		if (m[2] == tag && m[3] == cmd)
			return true;
	}
	return false;
}

static void ask(uint8_t tag, uint8_t cmd, uint32_t period, uint32_t count)
{
	uint8_t m[16] = { CH_SERVICE, T_REQUEST, tag, cmd };
	memcpy(m + 4, &period, 4);
	memcpy(m + 8, &count, 4);
	ask_raw(m, cmd == CMD_BATCH ? 16 : 4);
}

static void health_reset(void);

static void request_done(void)
{
	const uint8_t *m = requests[req_tail % ARRAY_SIZE(requests)].msg;
	if (m[2] == TAG_TIME && m[3] == CMD_SET_TIME)
		health_reset();
	req_tail++;
	req_sent = false;
	req_events = 0;
}

static void requests_run(uint32_t now)
{
	if (req_sent && now - req_t >= REPLY_MS) {
		const struct request *r = &requests[req_tail % ARRAY_SIZE(requests)];
		log_printf("hub: no %s to tag %02x command %02x, mcu status %u\n",
			   req_events ? "data" : "reply", r->msg[2], r->msg[3],
			   gpio_get(GPIO_MCU_STATUS));
		req_drops++;
		request_done();
	}
	if (!req_sent && req_tail != req_head && state == S_READY) {
		/* A sleeping MCU misses the frame: as the vendor does, gpio 62
		 * wakes it for MCU_WAKE_MS, as 114 rising is not enough. */
		if (mcu_waking ? now - mcu_waking_t < MCU_WAKE_MS : !gpio_get(GPIO_MCU_STATUS)) {
			if (!mcu_waking) {
				gpio_set(GPIO_WAKE_MCU, 1);
				mcu_waking = true;
				mcu_waking_t = now;
			}
			return;
		}
		if (mcu_waking) {
			gpio_set(GPIO_WAKE_MCU, 0);
			mcu_waking = false;
		}
		const struct request *r = &requests[req_tail % ARRAY_SIZE(requests)];
		send(r->msg, r->len);
		req_sent = true;
		req_t = now;
	}
}

static bool baro_on, baro_cycle, baro_flushed;
static uint32_t baro_act_rtc_t, baro_act_t, baro_flush_t, baro_tried_t, baro_last, baro_reads,
	baro_lost;

/* fixed: steps taken from the clock before a set time. */
static struct {
	uint32_t time_s, steps;
	int32_t pressure;
	bool fixed;
} kept[KEPT];

static unsigned kept_head, kept_tail;

static struct {
	uint32_t minute;
	int32_t steps;
	uint8_t upto; /* the second of the minute its steps go to */
} minutes[MINUTES];

static unsigned minutes_n;
static uint32_t health_base, health_until, health_records, health_flushes, climb_steps;
static int16_t health_count = -1;
static uint8_t health_status, health_kind;
static bool ap_awake = true, device_asleep;
static uint32_t ap_awake_t;

static void baro_start(void)
{
	ask(TAG_PRESSURE, CMD_BATCH, PRESSURE_S * 1000, PRESSURE_BATCH);
	ask(TAG_PRESSURE, CMD_ACTIVATE, 0, 0);
	baro_cycle = true;
	baro_tried_t = rtc_read();
}

static uint32_t steps_at(uint32_t t);

/* Once the old clock's records are in: the readings kept take their
 * steps from them. */
static void health_reset(void)
{
	for (unsigned i = kept_tail; i != kept_head; i++)
		if (!kept[i % KEPT].fixed) {
			kept[i % KEPT].steps = steps_at(kept[i % KEPT].time_s);
			kept[i % KEPT].fixed = true;
		}
	health_base = steps_at(UINT32_MAX);
	minutes_n = 0;
	health_until = 0;
}

/* Activated with a batch of 0 it would not open again after a
 * deactivate. After a set time the reset waits for the time's reply. */
static void health_start(bool reset)
{
	ask(TAG_HEALTH, CMD_BATCH, HEALTH_MS, 1);
	ask(TAG_HEALTH, CMD_ACTIVATE, 0, 0);
	if (reset)
		health_reset();
}

static void health_record(uint32_t ts, int32_t count)
{
	uint32_t m = ts / 60;
	health_records++;
	if ((int32_t)(ts - health_until) > 0)
		health_until = ts;
	for (unsigned i = 0; i < minutes_n; i++)
		if (minutes[i].minute == m) {
			minutes[i].steps = count;
			minutes[i].upto = (uint8_t)(ts % 60);
			return;
		}
	if (minutes_n == MINUTES) {
		health_base += (uint32_t)minutes[0].steps;
		memmove(&minutes[0], &minutes[1], sizeof minutes[0] * --minutes_n);
	}
	minutes[minutes_n].minute = m;
	minutes[minutes_n].upto = (uint8_t)(ts % 60);
	minutes[minutes_n++].steps = count;
}

/* The steps up to t. Awake a record has the minute so far, so they are
 * taken as walked evenly up to its time, asleep over the whole minute. */
static uint32_t steps_at(uint32_t t)
{
	uint32_t m = t / 60, n = health_base;
	for (unsigned i = 0; i < minutes_n; i++)
		if (minutes[i].minute < m || (minutes[i].minute == m && t % 60 >= minutes[i].upto))
			n += (uint32_t)minutes[i].steps;
		else if (minutes[i].minute == m)
			n += (uint32_t)minutes[i].steps * (t % 60 + 1) / (minutes[i].upto + 1u);
	return n;
}

/* The newest reading was taken at the last tick before the flush. Past
 * the FIFO's 50 the oldest kept comes last, out of order. */
static void baro_samples(const uint8_t *d, unsigned n)
{
	if (!baro_flushed)
		return;
	baro_flushed = false;
	uint32_t ticks = (baro_flush_t - baro_act_t) / 1000 / PRESSURE_S;
	if (n >= PRESSURE_FIFO && ticks > PRESSURE_FIFO) {
		baro_lost += ticks - (PRESSURE_FIFO - 1);
		n = PRESSURE_FIFO - 1;
	}
	uint32_t first = ticks >= n ? ticks - n : 0;
	for (unsigned i = 0; i < n; i++) {
		uint32_t v;
		memcpy(&v, d + 4 * i, 4);
		if (kept_head - kept_tail == KEPT) {
			kept_tail++;
			baro_lost++;
		}
		kept[kept_head % KEPT].time_s = baro_act_rtc_t + (first + i + 1) * PRESSURE_S;
		kept[kept_head % KEPT].fixed = false;
		kept[kept_head++ % KEPT].pressure = (int32_t)v;
		baro_last = v;
		baro_reads++;
	}
}

/* The answer to the request sent last, timed from when it was sent, as
 * a late answer would move the readings to the next tick. */
static void baro_reply(const uint8_t *p, unsigned n)
{
	if (p[2] == TAG_PRESSURE && p[3] == CMD_FLUSH && n >= 7) {
		baro_flush_t = req_t;
		baro_flushed = p[6] == 0;
	} else if (p[2] == TAG_PRESSURE && p[3] == CMD_ACTIVATE && n >= 5) {
		baro_on = !p[4];
		baro_act_rtc_t = rtc_read();
		baro_act_t = req_t;
		baro_cycle = false;
	}
}

static void frame(const uint8_t *p, unsigned n)
{
	if (n < 3 || crc16(p, n) != 0xf0b8) {
		bad_frames++;
		if (n > 1)
			dump("bad frame", p, n);
		return;
	}
	n -= 2;
	frames++;
	if (n >= 7 && p[0] == CH_SERVICE && p[1] == T_RESPONSE && p[2] == TAG_HEALTH &&
	    p[3] == CMD_FLUSH) {
		health_flushes++;
		memcpy(&health_count, p + 4, 2);
		health_status = p[6];
		/* With the AP awake on gpio 108 the MCU sends a record only when
		 * the minute changed, so nothing left means none up to its last
		 * 5 s look, once it has been awake that long. */
		uint32_t t = rtc_read() - HEALTH_MS / 1000;
		if (health_status && ap_awake && (int32_t)(t - ap_awake_t) >= 0 &&
		    (int32_t)(t - health_until) > 0)
			health_until = t;
	}
	if (p[0] == CH_LOG) {
		char text[96];
		unsigned len = n - 1 < sizeof text - 1 ? n - 1 : sizeof text - 1;
		memcpy(text, p + 1, len);
		text[len] = 0;
		log_printf("hub: mcu: %s\n", text);
		return;
	}
	if (req_sent && n >= 4 && p[0] == CH_SERVICE && p[1] == T_RESPONSE &&
	    p[2] == requests[req_tail % ARRAY_SIZE(requests)].msg[2] &&
	    p[3] == requests[req_tail % ARRAY_SIZE(requests)].msg[3]) {
		baro_reply(p, n);
		if (p[3] == CMD_FLUSH && n >= 7 && !p[6]) {
			/* 0x40 in frames of 32 records, the last sent twice when full. */
			int16_t count;
			memcpy(&count, p + 4, 2);
			req_events = p[2] != TAG_HEALTH ? 1 :
				     count <= 0 ? 0 :
						  (unsigned)(count + 31) / 32 + (count % 32 == 0);
		}
		req_t = time_ms();
		if (!req_events)
			request_done();
		if (n >= 5 && p[3] != CMD_FLUSH && p[4])
			log_printf("hub: tag %02x command %02x failed (%u)\n", p[2], p[3], p[4]);
		return;
	}
	if (req_events && n >= 4 && p[0] == CH_SERVICE && p[1] == T_EVENT && p[3] == CMD_EVENT &&
	    p[2] == requests[req_tail % ARRAY_SIZE(requests)].msg[2]) {
		req_t = time_ms();
		if (!--req_events)
			request_done();
	}
	if (n >= 4 && p[0] == CH_SERVICE && p[1] == T_EVENT && p[2] == TAG_PRESSURE &&
	    p[3] == CMD_EVENT) {
		baro_samples(p + 4, (n - 4) / 4);
		return;
	}
	if (n >= 4 && p[0] == CH_SERVICE && p[1] == T_EVENT && p[2] == TAG_HEALTH &&
	    p[3] == CMD_EVENT) {
		for (unsigned i = 0; 4 + 16 * (i + 1) <= n; i++) {
			uint32_t ts;
			int16_t st;
			memcpy(&ts, p + 4 + 16 * i, 4);
			memcpy(&st, p + 4 + 16 * i + 4, 2);
			/* Unknown, maybe the kind of activity: logged to find out. */
			if (p[4 + 16 * i + 10] != health_kind) {
				health_kind = p[4 + 16 * i + 10];
				log_printf("hub: motion health kind %u at %lu, %d steps\n",
					   health_kind, ts, st);
			}
			health_record(ts, st > 0 ? st : 0);
		}
		return;
	}
	if (state == S_VERSION && n >= 4 && p[0] == CH_SERVICE && p[1] == T_RESPONSE &&
	    p[2] == TAG_VERSION) {
		unsigned len = n - 4 < sizeof version - 1 ? n - 4 : sizeof version - 1;
		memcpy(version, p + 4, len);
		version[len] = 0;
		log_printf("hub: version %s\n", version);
		enter(S_HANDSHAKE);
		request();
		return;
	}
	if (state == S_HANDSHAKE && n >= 3 && p[0] == CH_CONTROL && p[1] == T_RESPONSE &&
	    p[2] == 0) {
		log_printf("hub: handshake done\n");
		wake_pin_set(MPM_PIN_MCU_WAKE, WAKE_PIN_HIGH);
		load_calibration();
		parameter = 0;
		enter(S_PARAMETER);
		request();
		return;
	}
	if (state == S_PARAMETER && n >= 5 && p[0] == CH_SERVICE && p[1] == T_RESPONSE &&
	    p[2] == parameters[parameter][0] && p[3] == CMD_PARAMETER) {
		if (p[4])
			log_printf("hub: parameter %02x failed (%u)\n", p[2], p[4]);
		if (++parameter < ARRAY_SIZE(parameters)) {
			tries = 0;
			request();
		} else {
			enter(S_TILT);
			request();
		}
		return;
	}
	if (state == S_TILT && n >= 5 && p[0] == CH_SERVICE && p[1] == T_RESPONSE &&
	    p[2] == TAG_WRIST_TILT && p[3] == CMD_ACTIVATE) {
		log_printf("hub: wrist tilt %s (%u)\n", p[4] ? "failed" : "on", p[4]);
		enter(S_TILT_BATCH);
		request();
		return;
	}
	if (state == S_TILT_BATCH && n >= 5 && p[0] == CH_SERVICE && p[1] == T_RESPONSE &&
	    p[2] == TAG_WRIST_TILT && p[3] == CMD_BATCH) {
		log_printf("hub: wrist tilt every %u ms (%u)\n", TILT_PERIOD_MS, p[4]);
		enter(S_TIME);
		request();
		return;
	}
	if (state == S_TIME && n >= 5 && p[0] == CH_SERVICE && p[1] == T_RESPONSE &&
	    p[2] == TAG_TIME && p[3] == CMD_SET_TIME) {
		log_printf("hub: time set (%u)\n", p[4]);
		enter(S_STEPS);
		request();
		return;
	}
	if (state == S_STEPS && n >= 5 && p[0] == CH_SERVICE && p[1] == T_RESPONSE &&
	    p[2] == TAG_STEPS && p[3] == CMD_ACTIVATE) {
		log_printf("hub: step counter %s (%u)\n", p[4] ? "failed" : "on", p[4]);
		enter(S_READY);
		health_start(true);
		baro_start();
		return;
	}
	if (n >= 8 && p[0] == CH_SERVICE && p[1] == T_EVENT && p[2] == TAG_STEPS &&
	    p[3] == CMD_EVENT) {
		memcpy(&steps, p + n - 4 - (n - 4) % 4, 4);
		return;
	}
	if (n >= 9 && p[0] == CH_SERVICE && p[1] == T_EVENT && p[2] == TAG_HEART_RATE &&
	    p[3] == CMD_EVENT) {
		memcpy(&heart_rate, p + 4, 4);
		heart_status = p[8];
		heart_readings++;
		return;
	}
	/* Samples of 3 x int16 in the sensor's axes; the last one counts. */
	if (n >= 10 && p[0] == CH_SERVICE && p[1] == T_EVENT && p[2] == TAG_ACCEL &&
	    p[3] == CMD_EVENT) {
		const uint8_t *q = p + 4 + (n - 10) / 6 * 6;
		int16_t a = (int16_t)(q[0] | q[1] << 8), b = (int16_t)(q[2] | q[3] << 8),
			c = (int16_t)(q[4] | q[5] << 8);
		accel[0] = b;
		accel[1] = (int16_t)-a;
		accel[2] = c;
		accel_new = true;
		return;
	}
	if (state == S_READY && n >= 4 && p[0] == CH_SERVICE && p[1] == T_RESPONSE) {
		if (n >= 5 && p[3] != CMD_FLUSH && p[4]) {
			log_printf("hub: tag %02x command %02x failed (%u)\n", p[2], p[3], p[4]);
			/* Still on, as it goes on streaming: tried again. */
			if (p[2] == TAG_ACCEL && p[3] == CMD_DEACTIVATE)
				accel_on = true;
		}
		return;
	}
	if (n >= 4 && p[0] == CH_SERVICE && p[1] == T_EVENT && p[2] == TAG_WRIST_TILT &&
	    p[3] == CMD_EVENT) {
		log_printf("hub: wrist tilt\n");
		tilted = true;
		tilts++;
		return;
	}
	dump("frame", p, n);
}

static void receive(void)
{
	uint8_t buf[64];
	unsigned n;
	while ((n = uart_read(UART, buf, sizeof buf)))
		for (unsigned i = 0; i < n; i++) {
			uint8_t c = buf[i];
			if (c == 0x7e) {
				frame(rx_buf, rx_len);
				rx_len = 0;
				rx_esc = false;
			} else if (c == 0x7d) {
				rx_esc = true;
			} else if (rx_len < sizeof rx_buf) {
				rx_buf[rx_len++] = rx_esc ? c ^ 0x20 : c;
				rx_esc = false;
			}
		}
}

static bool stm32_init(void)
{
	gpio_config(GPIO_BOOT0, 0, GPIO_OUTPUT, GPIO_PULL_DOWN, 2);
	gpio_set(GPIO_BOOT0, 0);
	gpio_config(GPIO_BOOT1, 0, GPIO_OUTPUT, GPIO_PULL_DOWN, 2);
	gpio_set(GPIO_BOOT1, 0);
	gpio_config(GPIO_WAKE_MCU, 0, GPIO_OUTPUT, GPIO_PULL_DOWN, 2);
	gpio_set(GPIO_WAKE_MCU, 0);
	gpio_config(GPIO_AP_STATUS, 0, GPIO_OUTPUT, GPIO_PULL_DOWN, 2);
	gpio_set(GPIO_AP_STATUS, 1);
	gpio_config(GPIO_MCU_WAKE, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_config(GPIO_MCU_STATUS, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_config(GPIO_RESET, 0, GPIO_OUTPUT, GPIO_PULL_UP, 2);
	gpio_set(GPIO_RESET, 0);
	delay_ms(RESET_MS);
	gpio_set(GPIO_RESET, 1);
	if (uart_init(UART, GPIO_UART, FUNC_UART, 115200, false)) {
		enter(S_FAILED);
		return false;
	}
	enter(S_BOOT);
	return true;
}

static void stm32_poll(void)
{
	if (state == S_OFF || state == S_FAILED)
		return;
	receive();
	uint32_t now = time_ms();
	requests_run(now);
	if (gpio_get(GPIO_MCU_WAKE))
		wake_t = now;
	if (state == S_BOOT && now - state_t >= BOOT_MS) {
		enter(S_VERSION);
		request();
	} else if (state >= S_VERSION && state <= S_STEPS && now - state_t >= REPLY_MS) {
		if (tries == TRIES) {
			log_printf("hub: no %s reply, mcu status %u\n",
				   state == S_VERSION   ? "version" :
				   state == S_HANDSHAKE ? "handshake" :
				   state == S_PARAMETER ? "parameter" :
				   state == S_TIME      ? "time" :
				   state == S_STEPS     ? "step counter" :
							  "wrist tilt",
				   gpio_get(GPIO_MCU_STATUS));
			enter(S_FAILED);
		} else {
			request();
		}
	} else if (state == S_READY && accel_on != accel_want && now - accel_t >= ACCEL_RETRY_MS) {
		accel_apply();
	}
}

static int stm32_send(const uint8_t *p, unsigned n)
{
	return state == S_READY && ask_raw(p, n) ? 0 : -EIO;
}

/* What the MCU holds is taken first, with the times of the clock it was
 * kept by; motion health reads the clock once, so it starts again. */
static void stm32_set_time(void)
{
	uint8_t m[12];
	if (state != S_READY)
		return;
	ask(TAG_HEALTH, CMD_FLUSH, 0, 0);
	ask(TAG_HEALTH, CMD_DEACTIVATE, 0, 0);
	if (baro_on) {
		ask(TAG_PRESSURE, CMD_FLUSH, 0, 0);
		ask(TAG_PRESSURE, CMD_DEACTIVATE, 0, 0);
	}
	time_request(m);
	ask_raw(m, sizeof m);
	health_start(false);
	baro_start();
	ap_awake_t = rtc_read();
}

static uint32_t stm32_steps(void)
{
	return steps;
}

/* As the vendor HAL does for each sensor, the delay goes before the
 * activation: 200 ms, sensorfw's for heart rate. Activated without it,
 * the MCU sent no rate a second time. */
static void stm32_heart_rate_set_enabled(bool enabled)
{
	static const uint8_t delay[] = {
		CH_SERVICE, T_REQUEST, TAG_HEART_RATE, CMD_SET_DELAY, HEART_RATE_DELAY_MS, 0, 0, 0
	};
	uint8_t msg[] = { CH_SERVICE, T_REQUEST, TAG_HEART_RATE,
			  enabled ? CMD_ACTIVATE : CMD_DEACTIVATE };
	if (enabled == heart_on || (enabled && stm32_send(delay, sizeof delay)) ||
	    stm32_send(msg, sizeof msg))
		return;
	heart_on = enabled;
	heart_rate = HUB_NONE;
	heart_readings = 0;
	log_printf("hub: heart rate %s\n", enabled ? "on" : "off");
}

static uint32_t stm32_heart_rate(uint8_t *status, unsigned *readings)
{
	if (status)
		*status = heart_status;
	if (readings)
		*readings = heart_on ? heart_readings : 0;
	return heart_on ? heart_rate : HUB_NONE;
}

static void accel_apply(void)
{
	static const uint8_t delay[] = { CH_SERVICE,     T_REQUEST, TAG_ACCEL, CMD_SET_DELAY,
					 ACCEL_DELAY_MS, 0,         0,         0 };
	bool on = accel_want;
	uint8_t m[] = { CH_SERVICE, T_REQUEST, TAG_ACCEL, on ? CMD_ACTIVATE : CMD_DEACTIVATE };
	accel_t = time_ms();
	if (on == accel_on || (on && stm32_send(delay, sizeof delay)) || stm32_send(m, sizeof m))
		return;
	accel_on = on;
	accel_new = false;
}

static void stm32_accel_set_enabled(bool enabled)
{
	accel_want = enabled;
	accel_apply();
}

/* The newest sample since the last call: x to the right of the screen,
 * y to its top, z out of it, as Android has them. */
static bool stm32_accel(int16_t v[3])
{
	if (!accel_want || !accel_on || !accel_new)
		return false;
	memcpy(v, accel, sizeof accel);
	accel_new = false;
	return true;
}

static bool stm32_tilted(void)
{
	bool t = tilted;
	tilted = false;
	return t;
}

static bool stm32_can_power_collapse(void)
{
	return state != S_READY || (!gpio_get(GPIO_MCU_WAKE) &&
				    time_ms() - wake_t >= WAKE_HOLD_MS && req_tail == req_head);
}

static void stm32_flush_steps(void)
{
	if (state == S_READY)
		ask(TAG_HEALTH, CMD_FLUSH, 0, 0);
}

static void stm32_power_collapse(bool down)
{
	if (state >= S_TILT && state <= S_READY) {
		gpio_set(GPIO_AP_STATUS, !down);
		if (!ap_awake && !down)
			ap_awake_t = rtc_read();
		ap_awake = !down;
	}
	if (!down && gpio_get(GPIO_MCU_WAKE)) {
		wake_t = time_ms();
		mcu_wakes++;
	}
}

/* Not on every wake from a power collapse: the answer keeps the watch
 * up until it is in. */
static void stm32_asleep(bool asleep)
{
	device_asleep = asleep;
	if (!asleep)
		stm32_flush_steps();
}

static void stm32_device_changed(struct device_state now, struct device_state was)
{
	if (now.awake != was.awake)
		stm32_asleep(!now.awake);
}

/* A flush once the FIFO has a minute of readings, two asleep; each reading goes out
 * once motion health has said up to its time, or after HEALTH_WAIT_S. */
static unsigned stm32_climbs(struct hub_climb *c, unsigned max)
{
	uint32_t now = rtc_read();
	if (baro_cycle && (int32_t)(now - baro_tried_t) >= 2 * PRESSURE_ASK_S)
		baro_cycle = baro_on = false;
	if (state == S_READY && !baro_cycle) {
		if (baro_on && (int32_t)(now - baro_act_rtc_t) >=
				       (device_asleep ? PRESSURE_ASLEEP_S : PRESSURE_ASK_S)) {
			ask(TAG_HEALTH, CMD_FLUSH, 0, 0);
			ask(TAG_PRESSURE, CMD_FLUSH, 0, 0);
			ask(TAG_PRESSURE, CMD_DEACTIVATE, 0, 0);
			baro_start();
		} else if (!baro_on && (int32_t)(now - baro_tried_t) >= PRESSURE_ASK_S) {
			baro_start();
		}
	}
	unsigned k = 0;
	/* Past HEALTH_WAIT_S a reading goes without its minute, unless a
	 * flush asked for is bringing it. A minute's record taken as walked
	 * evenly can give fewer steps than were sent already. */
	bool flushing = asked(TAG_HEALTH, CMD_FLUSH);
	for (; k < max && kept_tail != kept_head; k++, kept_tail++) {
		uint32_t t = kept[kept_tail % KEPT].time_s;
		bool fixed = kept[kept_tail % KEPT].fixed;
		if (!fixed && (int32_t)(t - health_until) > 0 &&
		    (flushing || (int32_t)(now - t) < HEALTH_WAIT_S))
			break;
		uint32_t s = fixed ? kept[kept_tail % KEPT].steps : steps_at(t);
		if ((int32_t)(s - climb_steps) > 0)
			climb_steps = s;
		c[k] = (struct hub_climb){ t * 1000, climb_steps, kept[kept_tail % KEPT].pressure };
	}
	return k;
}

static void stm32_status(say_fn say)
{
	static const char *const names[] = { "off",        "booting",   "version",
					     "handshake",  "parameter", "wrist tilt",
					     "tilt batch", "time",      "step counter",
					     "ready",      "failed" };
	struct uart_stats uart;
	uart_get_stats(UART, &uart);
	say("hub: %s, version %s, %lu tilts, %lu mcu wakes, %lu frames, %lu bad, uart %lu/%lu/%lu, mcu status %u wake %u\n",
	    names[state], version[0] ? version : "?", tilts, mcu_wakes, frames, bad_frames,
	    uart.rx_bytes, uart.tx_bytes, uart_sum_errors(&uart), gpio_get(GPIO_MCU_STATUS),
	    gpio_get(GPIO_MCU_WAKE));
	say("hub: steps %ld, heart rate %s %ld status %u\n", steps == HUB_NONE ? -1L : (long)steps,
	    heart_on ? "on" : "off", heart_rate == HUB_NONE ? -1L : (long)heart_rate, heart_status);
	say("hub: accelerometer %s %d %d %d\n", accel_on ? "on" : "off", accel[0], accel[1],
	    accel[2]);
	say("hub: motion health: %lu flushes, last %d records status %u\n", health_flushes,
	    health_count, health_status);
	say("hub: barometer %s, %lu reads, last %lu.%02lu hPa, %lu lost, %u waiting; %lu health records, %lu requests dropped\n",
	    baro_on ? "on" : "off", baro_reads, baro_last / 2048, baro_last % 2048 * 100 / 2048,
	    baro_lost, kept_head - kept_tail, health_records, req_drops);
}

const struct hub_driver hub_stm32 = {
	.init = stm32_init,
	.poll = stm32_poll,
	.send = stm32_send,
	.set_time = stm32_set_time,
	.get_steps = stm32_steps,
	.flush_steps = stm32_flush_steps,
	.heart_rate_set_enabled = stm32_heart_rate_set_enabled,
	.get_heart_rate = stm32_heart_rate,
	.take_tilt = stm32_tilted,
	.accel_set_enabled = stm32_accel_set_enabled,
	.take_accel = stm32_accel,
	.take_climbs = stm32_climbs,
	.can_power_collapse = stm32_can_power_collapse,
	.power_collapse = stm32_power_collapse,
	.device_changed = stm32_device_changed,
	.status = stm32_status,
};
