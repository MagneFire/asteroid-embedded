/* The Huawei Watch 2's sensor hub: an MCU on SPI with no chip select,
 * paced by four lines instead. To write, the AP raises its wake line,
 * waits for the hub to raise the write line, clocks a frame out and
 * drops its wake line. The hub raises its own wake line when it has a
 * frame; the AP raises the read line, waits for the hub to drop its wake
 * line, clocks a frame in and drops the read line. Every frame is
 * XPRO_FRAME bytes. The hub also raises a line of its own on a wrist
 * tilt. The AP's status line tells the hub whether it is awake, high
 * while it is. The reset line holds the hub in reset while high; BOOT0
 * low starts its firmware rather than its ROM. On the way up it gets its
 * sensors' calibration from nvdata, then the time. The step counter and
 * wrist tilt run throughout, heart rate, the accelerometer, the light
 * sensor and the wear sensor on request. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "lib/bytes.h"
#include "fusion.h"
#include "hub.h"
#include "display/display.h"
#include "storage/storage.h"
#include "power_policy.h"
#include "settings.h"
#include "xpro_proto.h"

#define PINS (board->hub_pins)

#define SPI_HZ           8000000
#define SPI_MODE         0
#define RESET_MS         20
#define POWER_MS         50
#define BOOT_MS          1000
#define REPLY_MS         2000
#define TRIES            6
#define STEP_US          100
#define WRITE_STEPS      5000
#define READ_STEPS       50
#define FRAMES_PER_POLL  16
#define LEVEL_MS         100
#define HEART_RATE_MS    200
#define ACCEL_MS         100
#define LIGHT_MS         200
#define COMPASS_MS       50
#define GPS_MS           1000
#define FIXES            16
#define PRESSURE_MS      1000
#define PRESSURE_WAIT_MS 5000
#define GYRO_RAD_PER_LSB 0.0012211112f
/* What the vendor's daemon sends: its theme, the panel and its default
 * battery thresholds. */
#define ULPM_STYLE  1
#define ULPM_DEPTH  8
#define ULPM_SIZE   390
#define ULPM_OFF_MV 2999
#define ULPM_LOW_MV 3154
#define ULPM_NONE   (-2)

enum state {
	S_OFF,
	S_BOOT,
	S_VERSION,
	S_PARAMETER,
	S_TIME,
	S_READY,
	S_FAILED,
	S_TIMEPIECE
};

enum {
	W_TILT = 1 << 0,
	W_STEPS = 1 << 1,
	W_HEART_RATE = 1 << 2,
	W_ACCEL = 1 << 3,
	W_LIGHT = 1 << 4,
	W_GYRO = 1 << 5,
	W_MAG = 1 << 6,
	W_WEAR = 1 << 7,
	W_GPS = 1 << 8,
	W_PRESSURE = 1 << 9
};

static const struct {
	uint8_t sensor;
	uint32_t period_ms;
} sensors[] = {
	{ XPRO_WRIST_TILT, 0 },
	{ XPRO_STEP_COUNTER, 0 },
	{ XPRO_HEART_RATE, HEART_RATE_MS },
	{ XPRO_ACCEL, ACCEL_MS },
	{ XPRO_LIGHT, LIGHT_MS },
	{ XPRO_GYRO, COMPASS_MS },
	{ XPRO_MAG, COMPASS_MS },
	{ XPRO_WEAR, 0 },
	{ XPRO_FLP, GPS_MS },
	{ XPRO_PRESSURE, PRESSURE_MS },
};

/* The calibration the hub gets for each sensor, in the order the
 * vendor sends it, zeros where nvdata has none. */
static struct {
	uint8_t sensor, len;
	uint8_t values[26];
} parameters[] = {
	{ XPRO_ACCEL, 26, { 0 } },
	{ XPRO_GYRO, 6, { 0 } },
	{ XPRO_MAG, 16, { 0 } },
	{ XPRO_PRESSURE, 4, { 0 } },
	{ XPRO_IR, 12, { 0x10, [10] = 10 } },
	{ XPRO_LIGHT, 8, { 0 } },
	{ XPRO_CAPACITANCE, 4, { 0 } },
	{ XPRO_GPS, 1, { 0 } },
};

static enum state state;
static uint32_t state_t, read_t;
static unsigned tries, parameter;
static volatile bool data_irq, tilted;
static bool in_receive;
static uint8_t frame[XPRO_FRAME];
static struct xpro_rx receiver;
static char version[48];
static unsigned wanted = W_TILT | W_STEPS, enabled;
static volatile uint32_t gestures;
static uint32_t tilts, frames, bad_frames, messages, reports, write_timeouts, read_timeouts,
	refusals;
static uint32_t steps = HUB_NONE, heart_rate = HUB_NONE;
static uint8_t heart_status;
static unsigned heart_readings;
static int16_t accel[3];
static bool accel_new, accel_wanted, have_accel;
static int32_t lux = -1;
static bool compass_wanted, have_gyro;
static float gyro[3], mag[3];
static int mag_status = -1;
static struct fusion fusion;
static uint32_t compass_t;
static int wear_state = -1, wear_raw = -1;
static int64_t ulpm_result = ULPM_NONE;
static struct hub_fix fixes[FIXES];
static unsigned fix_head, fix_n;
static struct xpro_fix last_fix;
static uint32_t fix_count, fix_rejected;
static uint8_t satellites[2];
static bool pressure_new, is_asleep;
static int32_t pressure;
static uint32_t pressure_t;

static void enter(enum state s)
{
	state = s;
	state_t = time_ms();
	tries = 0;
}

static bool read_frame(void)
{
	unsigned i = 0;
	gpio_set(PINS.read_sync, 1);
	do
		delay_us(STEP_US);
	while (gpio_get(PINS.mcu_wake) && ++i <= READ_STEPS);
	if (i > READ_STEPS)
		read_timeouts++;
	int ret = spi_xfer(PINS.spi, NULL, frame, XPRO_FRAME);
	gpio_set(PINS.read_sync, 0);
	read_t = time_ms();
	return ret == 0;
}

static void message(void);

/* Up to FRAMES_PER_POLL frames, for each edge of the hub's wake line,
 * and one for a level high that long after the last read, in case an
 * edge went by unseen. */
static void receive(void)
{
	if (in_receive)
		return;
	in_receive = true;
	for (unsigned i = 0; i < FRAMES_PER_POLL; i++) {
		if (!data_irq && !(gpio_get(PINS.mcu_wake) && time_ms() - read_t >= LEVEL_MS))
			break;
		data_irq = false;
		if (!read_frame())
			continue;
		frames++;
		const char *why = NULL;
		int ret = xpro_rx_feed(&receiver, frame, &why);
		if (ret == XPRO_BAD) {
			if (frame[0] || frame[1])
				log_printf(
					"hub: bad frame (%s): %02x %02x %02x %02x %02x %02x %02x\n",
					why, frame[0], frame[1], frame[2], frame[3], frame[4],
					frame[5], frame[6]);
			bad_frames++;
		} else if (ret == XPRO_OK) {
			messages++;
			message();
		}
	}
	in_receive = false;
}

static int write_frame(void)
{
	unsigned i = 0;
	gpio_set(PINS.wake_mcu, 1);
	do {
		delay_us(STEP_US);
		if (!(i % 1000))
			wdt_feed();
		if (++i > WRITE_STEPS) {
			gpio_set(PINS.wake_mcu, 0);
			write_timeouts++;
			return -ETIMEDOUT;
		}
	} while (!gpio_get(PINS.write_sync));
	int ret = spi_xfer(PINS.spi, frame, NULL, XPRO_FRAME);
	gpio_set(PINS.wake_mcu, 0);
	return ret;
}

/* A frame the hub has ready goes first, as it may not take one while it
 * waits to send; not from inside receive, which has just emptied it. */
static int send(uint8_t svc, uint8_t cmd, const uint8_t *payload, unsigned len)
{
	receive();
	if (!xpro_encode(frame, svc, cmd, payload, len))
		return -EINVAL;
	int ret = write_frame();
	if (ret)
		log_printf("hub: %02x %02x not sent, write line %u\n", svc, cmd,
			   gpio_get(PINS.write_sync));
	return ret;
}

static void send_time(void)
{
	uint8_t p[16];
	/* The firmware keeps local time, so the hub gets it with no offset. */
	send(XPRO_SVC_DEVICE, XPRO_DEV_SET_TIME, p, xpro_time_request(p, rtc_read(), 0));
}

static int nvdata(const char *path, uint8_t buf[64])
{
	memset(buf, 0, 64);
	return storage_read_file("nvdata", path, buf, 63);
}

static uint32_t number(const uint8_t *s)
{
	const char *p = (const char *)s;
	while (*p == ' ' || *p == '\n')
		p++;
	bool minus = *p == '-';
	uint32_t v = (uint32_t)strtoul(p + minus, NULL, 10);
	return minus ? -v : v;
}

static void put_le(uint8_t *p, uint32_t v, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

/* As the vendor reads them: the six-face accelerometer calibration, or
 * else the one-face one if its offsets are in range, each behind a type
 * of 2 or 1; the gyroscope's offsets; the pressure offset, the light
 * sensor's gain and the infrared one as text; the wear sensor's two
 * 16-bit values. */
static void load_calibration(void)
{
	uint8_t b[64];
	if (nvdata("/acccalibration_six", b) > 0) {
		put_le(parameters[0].values, 2, 2);
		memcpy(parameters[0].values + 2, b, 24);
	} else if (nvdata("/accclibration", b) > 0) {
		bool ok = true;
		for (int i = 0; i < 3; i++) {
			int16_t a = (int16_t)(b[2 * i] | b[2 * i + 1] << 8);
			ok = ok && a >= -626 && a <= 626;
		}
		if (ok) {
			put_le(parameters[0].values, 1, 2);
			memcpy(parameters[0].values + 2, b, 24);
		}
	}
	if (nvdata("/gyroclibration", b) > 0)
		memcpy(parameters[1].values, b, 6);
	if (nvdata("/BARO", b) > 0)
		put_le(parameters[3].values, number(b), 4);
	if (nvdata("/IRKK", b) > 0)
		put_le(parameters[4].values + 10, number(b), 2);
	if (nvdata("/ALS", b) > 0)
		put_le(parameters[5].values, number(b), 4);
	if (nvdata("/CAP", b) > 0)
		memcpy(parameters[6].values, b, 4);
	log_printf("hub: calibration accel type %u, light %lu\n", parameters[0].values[0],
		   le32(parameters[5].values));
}

static void request(void)
{
	uint8_t p[64];
	if (state == S_VERSION)
		send(XPRO_SVC_DEVICE, XPRO_DEV_VERSION, p, xpro_version_request(p));
	else if (state == S_PARAMETER)
		send(XPRO_SVC_SENSOR, XPRO_SNS_PARAMETER, p,
		     xpro_parameter_request(p, parameters[parameter].sensor,
					    parameters[parameter].values,
					    parameters[parameter].len));
	else if (state == S_TIME)
		send_time();
	tries++;
	state_t = time_ms();
}

/* Wait briefly for the hub's reply before sending the next command so
 * back-to-back sensor commands are not dropped. */
static void wait_reply(uint32_t before)
{
	for (uint32_t t0 = time_ms(); messages == before && time_ms() - t0 < 50;) {
		receive();
		if (messages == before)
			delay_ms(1);
	}
}

/* Each sensor whose wanted state differs, the period before it is
 * turned on, as the vendor's HAL batches before it activates. */
static void apply(void)
{
	if (state != S_READY)
		return;
	for (unsigned i = 0; i < ARRAY_SIZE(sensors); i++) {
		unsigned bit = 1u << i;
		bool want = wanted & bit;
		if (want == !!(enabled & bit))
			continue;
		uint8_t p[32];
		uint8_t id = sensors[i].sensor;
		if (want && sensors[i].period_ms) {
			uint32_t m = messages;
			if (send(XPRO_SVC_SENSOR, XPRO_SNS_BATCH, p,
				 xpro_batch_request(p, id, sensors[i].period_ms, 0)))
				continue;
			wait_reply(m);
		}
		uint32_t m = messages;
		if (want ? send(XPRO_SVC_SENSOR, XPRO_SNS_ACTIVATE, p,
				xpro_activate_request(p, id, 1)) :
			   send(XPRO_SVC_SENSOR, XPRO_SNS_DEACTIVATE, p,
				xpro_sensor_request(p, id)))
			continue;
		wait_reply(m);
		enabled ^= bit;
		log_printf("hub: sensor %02x %s\n", id, want ? "on" : "off");
	}
}

static void want(unsigned bit, bool w)
{
	if (w)
		wanted |= bit;
	else
		wanted &= ~bit;
	apply();
}

static void flp(const struct xpro_report *r)
{
	if (!(wanted & W_GPS))
		return;
	for (unsigned i = 0; i + XPRO_FLP_RECORD <= r->len; i += XPRO_FLP_RECORD) {
		const uint8_t *rec = r->data + i;
		struct xpro_fix f;
		int kind = xpro_flp(rec, &f);
		if (kind == XPRO_FLP_SATELLITES) {
			unsigned system, n = xpro_flp_satellites(rec, &system);
			if (system < ARRAY_SIZE(satellites))
				satellites[system] = (uint8_t)n;
		}
		if (kind != XPRO_FLP_FIX)
			continue;
		last_fix = f;
		if (!f.passed) {
			fix_rejected++;
			continue;
		}
		if (!fix_count++)
			log_printf("hub: first fix, within %u m\n", (unsigned)f.accuracy);
		if (fix_n == FIXES) {
			fix_head = (fix_head + 1) % FIXES;
			fix_n--;
		}
		fixes[(fix_head + fix_n++) % FIXES] =
			(struct hub_fix){ f.lat, f.lon, f.speed, f.accuracy };
	}
}

static void report(void)
{
	struct xpro_report r;
	if (!xpro_report(receiver.data, receiver.len, &r)) {
		log_printf("hub: short report, %u bytes\n", receiver.len);
		return;
	}
	reports++;
	switch (r.sensor) {
	case XPRO_WRIST_TILT:
		tilted = true;
		tilts++;
		break;
	case XPRO_STEP_COUNTER:
		if (r.len >= 8)
			steps = le32(r.data + (r.len / 8 - 1) * 8 + 4);
		break;
	case XPRO_HEART_RATE:
		if (r.len >= 2) {
			const uint8_t *s = r.data + (r.len / 2 - 1) * 2;
			heart_rate = s[0] ? s[0] : HUB_NONE;
			heart_status = s[1];
			heart_readings += r.len / 2;
		}
		break;
	case XPRO_ACCEL:
		if (r.len >= 6) {
			const uint8_t *s = r.data + (r.len / 6 - 1) * 6;
			for (int i = 0; i < 3; i++)
				accel[i] = (int16_t)(s[2 * i] | s[2 * i + 1] << 8);
			accel_new = have_accel = true;
		}
		break;
	case XPRO_GYRO:
		if (r.len >= 6) {
			const uint8_t *s = r.data + (r.len / 6 - 1) * 6;
			for (int i = 0; i < 3; i++) {
				int16_t v = (int16_t)(s[2 * i] | s[2 * i + 1] << 8);
				gyro[i] = (float)v * GYRO_RAD_PER_LSB;
			}
			have_gyro = true;
		}
		break;
	case XPRO_MAG:
		if (r.len >= 13) {
			const uint8_t *s = r.data + (r.len / 13 - 1) * 13;
			memcpy(mag, s, sizeof mag);
			int st = (int)(int8_t)s[12];
			mag_status = st < 0 ? 0 : st > 3 ? 3 : st;
			if (compass_wanted && have_accel) {
				uint32_t now = time_ms();
				float dt = (float)(now - compass_t) / 1000;
				compass_t = now;
				if (dt > 0.5f)
					dt = 0.5f;
				float a[3] = { accel[0], accel[1], accel[2] };
				fusion_update(&fusion, a, have_gyro ? gyro : NULL, mag, mag_status,
					      dt);
			}
		}
		break;
	case XPRO_LIGHT:
		if (r.len >= 4) {
			uint32_t v = le32(r.data + (r.len / 4 - 1) * 4);
			lux = v > INT32_MAX ? INT32_MAX : (int32_t)v;
		}
		break;
	case XPRO_PRESSURE:
		if ((wanted & W_PRESSURE) && !pressure_new && xpro_pressure(&r, &pressure))
			pressure_new = true;
		break;
	case XPRO_WEAR: {
		if (!(wanted & W_WEAR))
			break;
		int w = xpro_wear(&r);
		if (w >= 0 && (w != wear_state || r.data[0] != wear_raw)) {
			log_printf("hub: %s the wrist (%02x, %u bytes, status %u)\n",
				   w ? "on" : "off", r.data[0], r.len, r.status);
			wear_state = w;
			wear_raw = r.data[0];
		}
		break;
	}
	case XPRO_FLP:
		flp(&r);
		break;
	default:
		break;
	}
}

static void message(void)
{
	if (receiver.svc == XPRO_SVC_SENSOR && receiver.cmd == XPRO_SNS_REPORT) {
		report();
		return;
	}
	if (state == S_VERSION && receiver.svc == XPRO_SVC_DEVICE &&
	    receiver.cmd == XPRO_DEV_VERSION) {
		if (!xpro_version(receiver.data, receiver.len, version, sizeof version))
			strcpy(version, "?");
		log_printf("hub: version %s\n", version);
		load_calibration();
		parameter = 0;
		enter(S_PARAMETER);
		request();
		return;
	}
	int64_t result = xpro_result(receiver.data, receiver.len);
	if (result >= 0 && result != XPRO_RESULT_OK) {
		refusals++;
		log_printf("hub: %02x %02x refused (%lu)\n", receiver.svc, receiver.cmd,
			   (unsigned long)result);
	}
	if (receiver.svc == XPRO_SVC_SENSOR && receiver.cmd == XPRO_SNS_SET_ULPM) {
		ulpm_result = result;
		return;
	}
	if (state == S_PARAMETER && receiver.svc == XPRO_SVC_SENSOR &&
	    receiver.cmd == XPRO_SNS_PARAMETER) {
		if (++parameter < ARRAY_SIZE(parameters)) {
			tries = 0;
			request();
		} else {
			enter(S_TIME);
			request();
		}
	} else if (state == S_TIME && receiver.svc == XPRO_SVC_DEVICE &&
		   receiver.cmd == XPRO_DEV_SET_TIME) {
		log_printf("hub: ready\n");
		enter(S_READY);
		apply();
	} else if (result < 0) {
		log_printf("hub: message %02x %02x, %u bytes\n", receiver.svc, receiver.cmd,
			   receiver.len);
	}
}

static void data_edge(unsigned n)
{
	gpio_irq_ack(n);
	data_irq = true;
}

static void gesture_edge(unsigned n)
{
	gpio_irq_ack(n);
	if (wanted & W_TILT) {
		tilted = true;
		gestures++;
	}
}

static void out(unsigned pin, unsigned v)
{
	gpio_set(pin, v);
	gpio_config(pin, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
}

static void start(void)
{
	out(PINS.sensor_power, 0);
	out(PINS.boot0, 0);
	out(PINS.reset, 1);
	delay_ms(RESET_MS);
	gpio_set(PINS.sensor_power, 1);
	delay_ms(POWER_MS);
	gpio_set(PINS.reset, 0);
	enabled = 0;
	wear_state = wear_raw = -1;
	receiver.started = false;
	enter(S_BOOT);
}

static bool xpro_init(void)
{
	out(PINS.wake_mcu, 0);
	out(PINS.read_sync, 0);
	out(PINS.ap_status, 1);
	gpio_config(PINS.write_sync, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_config(PINS.mcu_wake, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_config(PINS.gesture, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	const uint8_t spi_pins[3] = { PINS.gpio, PINS.gpio + 1, PINS.gpio + 3 };
	if (spi_init(PINS.spi, spi_pins, PINS.func, SPI_MODE, SPI_HZ)) {
		log_printf("hub: no spi\n");
		enter(S_FAILED);
		return false;
	}
	gpio_irq_config(PINS.mcu_wake, GPIO_IRQ_EDGE_RISING, data_edge);
	gpio_irq_config(PINS.gesture, GPIO_IRQ_EDGE_RISING, gesture_edge);
	gpio_irq_enable(PINS.mcu_wake);
	gpio_irq_enable(PINS.gesture);
	start();
	return true;
}

static void xpro_poll(void)
{
	if (state == S_OFF || state == S_FAILED || state == S_TIMEPIECE)
		return;
	if (state == S_BOOT) {
		if (time_ms() - state_t >= BOOT_MS) {
			enter(S_VERSION);
			request();
		}
		return;
	}
	receive();
	/* Not from receive, as a send there would not get its reply. */
	if ((wanted & W_PRESSURE) && (pressure_new || time_ms() - pressure_t >= PRESSURE_WAIT_MS))
		want(W_PRESSURE, false);
	if (state != S_READY && time_ms() - state_t >= REPLY_MS) {
		if (tries < TRIES) {
			request();
		} else {
			log_printf("hub: no %s reply, wake line %u write line %u\n",
				   state == S_VERSION   ? "version" :
				   state == S_PARAMETER ? "parameter" :
							  "time",
				   gpio_get(PINS.mcu_wake), gpio_get(PINS.write_sync));
			enter(S_FAILED);
		}
	}
}

/* The first two bytes are the service and command, the rest the
 * payload. */
static int xpro_send(const uint8_t *p, unsigned n)
{
	return state == S_READY && n >= 2 ? send(p[0], p[1], p + 2, n - 2) : -EINVAL;
}

static void xpro_set_time(void)
{
	if (state == S_READY)
		send_time();
}

static uint32_t xpro_steps(void)
{
	return steps;
}

static void xpro_flush_steps(void)
{
	uint8_t p[16];
	if (state == S_READY && (enabled & W_STEPS))
		send(XPRO_SVC_SENSOR, XPRO_SNS_FLUSH, p, xpro_sensor_request(p, XPRO_STEP_COUNTER));
}

static void xpro_heart_rate_set_enabled(bool w)
{
	if (w != !!(wanted & W_HEART_RATE)) {
		heart_rate = HUB_NONE;
		heart_readings = 0;
	}
	want(W_HEART_RATE, w);
}

static uint32_t xpro_heart_rate(uint8_t *status, unsigned *readings)
{
	bool hr_on = enabled & W_HEART_RATE;
	if (status)
		*status = heart_status;
	if (readings)
		*readings = hr_on ? heart_readings : 0;
	return hr_on ? heart_rate : HUB_NONE;
}

static bool xpro_tilted(void)
{
	bool t = tilted;
	tilted = false;
	return t;
}

/* Until the hub is up the wanted state is kept for when it is. */
static bool xpro_tilt_set_enabled(bool w)
{
	want(W_TILT, w);
	return state != S_READY || w == !!(enabled & W_TILT);
}

static void xpro_accel_set_enabled(bool w)
{
	if (w != accel_wanted)
		accel_new = false;
	accel_wanted = w;
	want(W_ACCEL, accel_wanted || compass_wanted);
}

static bool xpro_accel(int16_t v[3])
{
	if (!(enabled & W_ACCEL) || !accel_new)
		return false;
	memcpy(v, accel, sizeof accel);
	accel_new = false;
	return true;
}

static void xpro_compass_set_enabled(bool w)
{
	if (w == compass_wanted)
		return;
	compass_wanted = w;
	if (w) {
		fusion_init(&fusion);
		mag_status = -1;
		have_gyro = false;
		compass_t = time_ms();
	}
	want(W_ACCEL, accel_wanted || compass_wanted);
	want(W_GYRO, compass_wanted);
	want(W_MAG, compass_wanted);
}

static int xpro_heading(float *degrees)
{
	float out[3];
	if (!compass_wanted || mag_status < 0 || !fusion_angles(&fusion, out))
		return -1;
	*degrees = out[0];
	return mag_status;
}

static void xpro_wear_set_enabled(bool w)
{
	if (!w)
		wear_state = wear_raw = -1;
	want(W_WEAR, w);
}

static int xpro_on_wrist(void)
{
	return enabled & W_WEAR ? wear_state : -1;
}

static bool xpro_gps_set_enabled(bool w)
{
	if (w && !(wanted & W_GPS)) {
		fix_head = fix_n = 0;
		fix_count = fix_rejected = 0;
		memset(satellites, 0, sizeof satellites);
	}
	want(W_GPS, w);
	return state != S_READY || w == !!(enabled & W_GPS);
}

static unsigned xpro_fixes(struct hub_fix *f, unsigned max)
{
	unsigned n = 0;
	for (; n < max && fix_n; n++, fix_n--) {
		f[n] = fixes[fix_head];
		fix_head = (fix_head + 1) % FIXES;
	}
	return n;
}

static bool xpro_pressure_start(void)
{
	if (state != S_READY || is_asleep)
		return false;
	if (!(wanted & W_PRESSURE)) {
		pressure_new = false;
		pressure_t = time_ms();
		want(W_PRESSURE, true);
	}
	return enabled & W_PRESSURE;
}

static bool xpro_pressure_read(int32_t *p)
{
	if (!pressure_new)
		return false;
	pressure_new = false;
	*p = pressure;
	return true;
}

static bool xpro_can_power_collapse(void)
{
	if (state == S_OFF || state == S_FAILED || state == S_TIMEPIECE)
		return true;
	return state == S_READY && !data_irq && !gpio_get(PINS.mcu_wake);
}

static void xpro_power_collapse(bool down)
{
	if (state != S_READY)
		return;
	wake_pin_set(PINS.mpm, down ? WAKE_PIN_HIGH : WAKE_PIN_OFF);
	wake_pin_set(PINS.gesture_mpm, down ? WAKE_PIN_HIGH : WAKE_PIN_OFF);
}

/* Tell the hub when the watch sleeps or wakes, and flush the steps it
 * held back while asleep. */
static void xpro_asleep(bool asleep)
{
	is_asleep = asleep;
	if (state != S_READY)
		return;
	gpio_set(PINS.ap_status, !asleep);
	if (asleep)
		want(W_PRESSURE, false);
	else
		xpro_flush_steps();
}

static void xpro_device_changed(struct device_state now, struct device_state was)
{
	if (now.awake != was.awake)
		xpro_asleep(!now.awake);
}

static void xpro_status(say_fn say)
{
	static const char *const names[] = { "off",  "booting", "version", "parameter",
					     "time", "ready",   "failed",  "timepiece" };
	say("hub: %s, version %s, %lu frames, %lu bad, %lu messages, %lu reports, %lu refused, write/read timeouts %lu/%lu\n",
	    names[state], version[0] ? version : "?", frames, bad_frames, messages, reports,
	    refusals, write_timeouts, read_timeouts);
	say("hub: lines wake %u write %u gesture %u, sensors on %02x wanted %02x, %lu tilts, %lu gestures\n",
	    gpio_get(PINS.mcu_wake), gpio_get(PINS.write_sync), gpio_get(PINS.gesture), enabled,
	    wanted, tilts, gestures);
	say("hub: steps %ld, heart rate %ld status %u, accelerometer %d %d %d, light %ld lux, on wrist %d, pressure %ld/4096 hPa\n",
	    steps == HUB_NONE ? -1L : (long)steps, heart_rate == HUB_NONE ? -1L : (long)heart_rate,
	    heart_status, accel[0], accel[1], accel[2], (long)lux, xpro_on_wrist(), (long)pressure);
	if (compass_wanted || mag_status >= 0) {
		float out[3];
		bool have = fusion_angles(&fusion, out);
		say("hub: compass %s, mag %d %d %d uT status %d, heading %d\n",
		    compass_wanted ? "on" : "off", (int)mag[0], (int)mag[1], (int)mag[2],
		    mag_status, have ? (int)out[0] : -1);
	}
	if (wanted & W_GPS) {
		say("hub: gps %s, satellites %u + %u, %lu fixes, %lu rejected\n",
		    enabled & W_GPS ? "on" : "off", satellites[0], satellites[1], fix_count,
		    fix_rejected);
		if (fix_count || fix_rejected)
			say("hub: last fix %ld %ld e-6 deg, within %u m, %u cm/s, hub time %lu\n",
			    (long)(last_fix.lat * 1e6f), (long)(last_fix.lon * 1e6f),
			    (unsigned)last_fix.accuracy, (unsigned)(last_fix.speed * 100),
			    last_fix.time);
	}
}

/* The vendor's Watch Mode: the hub resets and drives the panel itself
 * before it replies, so nothing here may touch the panel from the
 * request on, nor after no reply. After the reply the hub lets go of
 * the link lines. */
static bool xpro_timepiece(void)
{
	if (state != S_READY) {
		log_printf("hub: not ready, no timepiece\n");
		return false;
	}
	/* Watch Mode keeps the raise only with wrist tilt open as it
	 * starts; it opens no sensor itself. */
	bool tilt = wanted & W_TILT;
	if (setting_get(SETTING_TILT) != TILT_OFF) {
		uint32_t r = refusals;
		want(W_TILT, true);
		if (!(enabled & W_TILT) || refusals != r)
			log_printf("hub: wrist tilt not on, no raise in timepiece\n");
	}
	uint8_t p[32];
	unsigned n = xpro_ulpm_request(p, ULPM_STYLE, ULPM_DEPTH, ULPM_SIZE, ULPM_SIZE, ULPM_OFF_MV,
				       ULPM_LOW_MV);
	ulpm_result = ULPM_NONE;
	display_release();
	if (send(XPRO_SVC_SENSOR, XPRO_SNS_SET_ULPM, p, n)) {
		display_reclaim_from_mcu();
		want(W_TILT, tilt);
		return false;
	}
	for (uint32_t t0 = time_ms(); ulpm_result == ULPM_NONE && time_ms() - t0 < REPLY_MS;) {
		wdt_feed();
		receive();
		if (ulpm_result == ULPM_NONE)
			delay_ms(1);
	}
	if (ulpm_result == ULPM_NONE) {
		log_printf("hub: no watch mode reply, it may have the panel\n");
	} else if (ulpm_result != XPRO_RESULT_OK) {
		if (ulpm_result < 0)
			log_printf("hub: watch mode reply without a result\n");
		else
			log_printf("hub: watch mode refused (%ld)\n", (long)ulpm_result);
		display_reclaim_from_mcu();
		want(W_TILT, tilt);
		return false;
	}
	gpio_irq_disable(PINS.mcu_wake);
	gpio_irq_disable(PINS.gesture);
	enter(S_TIMEPIECE);
	log_printf("hub: timepiece\n");
	return true;
}

static bool xpro_light_init(void)
{
	return true;
}

static void xpro_light_start(void)
{
	if (!(wanted & W_LIGHT))
		lux = -1;
	want(W_LIGHT, true);
}

static int32_t xpro_light_finish(void)
{
	return enabled & W_LIGHT ? lux : -1;
}

static void xpro_light_keep(bool k)
{
	if (!k)
		lux = -1;
	want(W_LIGHT, k);
}

const struct light_driver light_xpro = {
	.init = xpro_light_init,
	.start = xpro_light_start,
	.finish = xpro_light_finish,
	.keep = xpro_light_keep,
};

const struct hub_driver hub_xpro = {
	.init = xpro_init,
	.poll = xpro_poll,
	.send = xpro_send,
	.set_time = xpro_set_time,
	.get_steps = xpro_steps,
	.flush_steps = xpro_flush_steps,
	.heart_rate_set_enabled = xpro_heart_rate_set_enabled,
	.get_heart_rate = xpro_heart_rate,
	.take_tilt = xpro_tilted,
	.tilt_set_enabled = xpro_tilt_set_enabled,
	.accel_set_enabled = xpro_accel_set_enabled,
	.take_accel = xpro_accel,
	.no_accel_asleep = true,
	.compass_set_enabled = xpro_compass_set_enabled,
	.get_heading = xpro_heading,
	.gps_set_enabled = xpro_gps_set_enabled,
	.take_fixes = xpro_fixes,
	.pressure_start = xpro_pressure_start,
	.take_pressure = xpro_pressure_read,
	.wear_set_enabled = xpro_wear_set_enabled,
	.get_on_wrist = xpro_on_wrist,
	.can_power_collapse = xpro_can_power_collapse,
	.power_collapse = xpro_power_collapse,
	.device_changed = xpro_device_changed,
	.status = xpro_status,
	.show_timepiece = xpro_timepiece,
};
