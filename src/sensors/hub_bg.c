/* hoki's BG coprocessor as the sensor hub, with the crown and the light
 * sensor, which are on its buses too. It runs the firmware built with this
 * one and does the work: here is only the link to it. It raises a line
 * while it has something for us. Without the BG the watch goes on without
 * all of these. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "lib/crc32.h"
#include "sensors/bg_proto.h"
#include "sensors/compass.h"
#include "sensors/fusion.h"
#include "sensors/hub.h"
#include "soc/qcom/bg_pil.h"
#include "soc/qcom/bgcom.h"
#include "storage/firmware.h"

#define PINS (board->hub_pins)

/* The motion sensor's own configuration comes with the vendor's firmware
 * for the BG. */
#define IMU_ID          0x24
#define IMU_PARTITION   "modem"
#define IMU_FILE        "/image/bg-wear.b02"
#define IMU_FILE_OFFSET 0x10ddc
#define IMU_CRC         0xcc7e5081u

#define VERSION_WAIT_MS 1000
#define REPLY_WAIT_MS   200
#define SEND_WAIT_MS    100
#define LIGHT_WAIT_MS   300
#define POLL_MS         5
#define CHECK_MS        1000
#define ERRORS_MAX      3
#define RESTARTS_MAX    2
#define READS_MAX       4
#define ACCEL_MS        100
#define LIGHT_MS        250
#define COMPASS_MS      20
#define LINE_MAX        160
#define BANK_SPI        0xff
#define MAG_UT          0.15f
#define GYRO_RAD_S      (3.14159265f / 180 / 16.4f)

static struct bg_decoder decoder;
static struct bg_version version;
static struct bg_raw_reply raw_reply;
static struct bg_steps steps;
static struct bg_accel accel;
static uint8_t next_seq, raw_seq;
static bool opened, running, has_version, has_raw_reply;
static bool has_accel, tilted, has_light, light_running, light_kept;
static struct bg_set_sensor sensors[BG_SENSORS];
static bool asleep, hint_unsent;
static uint32_t unsent_sensors;
static volatile bool pending;
static uint32_t steps_base, tilts, crown_reports;
static int32_t crown_counts, lux = -1;
static uint32_t light_t, read_t, check_t;
static uint32_t irqs, frames, errors, restarts;
static unsigned errors_in_row;

static bool compass_wanted, compass_ready;
static struct compass compass;
static struct fusion fusion;
static float field[3];
static int field_accuracy = -1;

static void line_irq(unsigned pin)
{
	gpio_irq_ack(pin);
	irqs++;
	pending = true;
}

static void take_log(const char *text, unsigned length)
{
	static char line[LINE_MAX];
	static unsigned used;
	for (unsigned i = 0; i < length; i++) {
		if (text[i] != '\n' && used < sizeof line - 1) {
			line[used++] = text[i];
			continue;
		}
		line[used] = 0;
		used = 0;
		log_printf("bg: %s\n", line);
	}
}

static void take_mag(const struct bg_mag *event)
{
	float raw[3], motion[3], turn[3];
	const float elapsed_s = COMPASS_MS / 1000.0f;
	if (!compass_wanted)
		return;
	for (int i = 0; i < 3; i++) {
		raw[i] = (float)event->field[i] * MAG_UT;
		motion[i] = (float)event->accel_mg[i];
		turn[i] = (float)event->gyro[i] * GYRO_RAD_S;
	}
	const float *gyro = event->has_motion ? turn : NULL;
	bool fresh = !event->overflow;
	field_accuracy = fresh ? compass_feed(&compass, raw, gyro, elapsed_s, field) :
				 compass_overflow(&compass);
	if (event->has_motion)
		fusion_update(&fusion, motion, gyro, fresh ? field : NULL,
			      fresh ? field_accuracy : 0, elapsed_s);
}

static void take_frame(const struct bg_frame *frame)
{
	frames++;
	switch (frame->header.type) {
	case BG_VERSION:
		bg_frame_read(frame, &version, sizeof version);
		has_version = true;
		break;
	case BG_CROWN_DELTA: {
		struct bg_crown_delta event;
		bg_frame_read(frame, &event, sizeof event);
		crown_counts += event.counts;
		crown_reports++;
		break;
	}
	case BG_ACCEL:
		bg_frame_read(frame, &accel, sizeof accel);
		has_accel = true;
		break;
	case BG_STEPS:
		bg_frame_read(frame, &steps, sizeof steps);
		break;
	case BG_WRIST_TILT:
		tilts++;
		tilted = true;
		break;
	case BG_LIGHT: {
		struct bg_light event;
		bg_frame_read(frame, &event, sizeof event);
		lux = event.lux;
		has_light = true;
		break;
	}
	case BG_MAG: {
		struct bg_mag event;
		bg_frame_read(frame, &event, sizeof event);
		take_mag(&event);
		break;
	}
	case BG_RAW_REPLY:
		if (frame->header.seq != raw_seq)
			break;
		bg_frame_read(frame, &raw_reply, sizeof raw_reply);
		has_raw_reply = true;
		break;
	case BG_LOG:
		take_log((const char *)frame->payload.bytes, frame->header.length);
		break;
	default:
		break;
	}
}

static int count_error(int error)
{
	errors += error != 0;
	errors_in_row = error ? errors_in_row + 1 : 0;
	return error;
}

static int receive(void)
{
	static uint32_t words[BG_FIFO_WORDS];
	read_t = time_ms();
	for (unsigned i = 0; i < READS_MAX; i++) {
		struct bgcom_state state;
		int ret = bgcom_read_state(&state);
		if (!ret && state.to_read > BG_FIFO_WORDS)
			ret = -EIO;
		if (!ret && state.to_read)
			ret = bgcom_read_fifo(words, state.to_read);
		if (count_error(ret))
			return ret;
		if (!state.to_read)
			return 0;
		for (unsigned k = 0; k < state.to_read; k++)
			if (bg_decoder_feed(&decoder, words[k]))
				take_frame(&decoder.frame);
	}
	return 0;
}

static int send(enum bg_type type, const void *payload, uint16_t length)
{
	uint32_t words[BG_FRAME_WORDS_MAX];
	int count = bg_frame_encode(words, (struct bg_header){ type, next_seq, length }, payload);
	if (count < 0)
		return count;
	uint32_t start_t = time_ms();
	for (;;) {
		struct bgcom_state state;
		int ret = bgcom_read_state(&state);
		if (!ret && state.to_write >= (uint32_t)count && state.to_write <= BG_FIFO_WORDS) {
			ret = bgcom_write_fifo(words, (uint32_t)count);
			next_seq++;
			return count_error(ret);
		}
		if (!ret && time_ms() - start_t > SEND_WAIT_MS)
			ret = -EBUSY;
		if (ret)
			return count_error(ret);
		delay_ms(1);
	}
}

static bool wait_for(const bool *arrived, uint32_t wait_ms)
{
	uint32_t start_t = time_ms();
	while (!receive() && !*arrived && time_ms() - start_t < wait_ms) {
		wdt_feed();
		delay_ms(1);
	}
	return *arrived;
}

static int ask_version(void)
{
	has_version = false;
	int ret = send(BG_PING, NULL, 0);
	if (ret)
		return ret;
	if (!wait_for(&has_version, VERSION_WAIT_MS))
		return -ETIMEDOUT;
	return version.protocol == BG_PROTO_VERSION ? 0 : -EINVAL;
}

static bool has_sensor(enum bg_sensor sensor)
{
	return running && (version.present & BIT(sensor));
}

static int configure_imu(void)
{
	static uint8_t config[BG_IMU_CONFIG_LENGTH];
	int length =
		firmware_read_from(IMU_PARTITION, IMU_FILE, IMU_FILE_OFFSET, config, sizeof config);
	if (length < 0)
		return length;
	if (length != sizeof config || crc32(0, config, sizeof config) != IMU_CRC)
		return -EINVAL;
	has_version = false;
	for (unsigned offset = 0; offset < sizeof config; offset += BG_IMU_CONFIG_CHUNK) {
		struct bg_imu_config chunk = { .offset = (uint16_t)offset,
					       .length = BG_IMU_CONFIG_CHUNK };
		if (chunk.length > sizeof config - offset)
			chunk.length = (uint16_t)(sizeof config - offset);
		memcpy(chunk.data, config + offset, chunk.length);
		int ret = send(BG_IMU_CONFIG, &chunk, sizeof chunk);
		if (ret)
			return ret;
		wdt_feed();
	}
	return wait_for(&has_version, VERSION_WAIT_MS) ? 0 : -ETIMEDOUT;
}

static int send_sensor(enum bg_sensor sensor)
{
	int ret = send(BG_SET_SENSOR, &sensors[sensor], sizeof sensors[sensor]);
	if (ret)
		unsent_sensors |= BIT(sensor);
	else
		unsent_sensors &= ~BIT(sensor);
	return ret;
}

static bool set_sensor(enum bg_sensor sensor, bool enabled, uint16_t period_ms)
{
	sensors[sensor] = (struct bg_set_sensor){ (uint8_t)sensor, enabled, period_ms };
	return !running || !send_sensor(sensor);
}

static int send_sleep_hint(void)
{
	const struct bg_sleep_hint hint = { .asleep = asleep };
	int ret = send(BG_SLEEP_HINT, &hint, sizeof hint);
	hint_unsent = ret != 0;
	return ret;
}

static bool has_unsent(void)
{
	return unsent_sensors || hint_unsent;
}

static void send_unsent(void)
{
	/* Each failure can take SEND_WAIT_MS, so the rest waits for the next poll. */
	for (unsigned i = 0; i < BG_SENSORS; i++)
		if ((unsent_sensors & BIT(i)) && send_sensor((enum bg_sensor)i))
			return;
	if (hint_unsent)
		(void)!send_sleep_hint();
}

static int send_crown_config(void)
{
	struct bg_crown_cfg config = { { 0 } };
	const char *ots = boot_get_arg("androidboot.ots=");
	if (ots)
		memcpy(config.ots, ots, strnlen(ots, sizeof config.ots));
	return send(BG_CROWN_CFG, &config, sizeof config);
}

static int start(void)
{
	running = pending = false;
	errors_in_row = 0;
	bg_decoder_init(&decoder);
	int ret = bg_pil_boot();
	if (ret)
		return ret;
	if (!opened) {
		gpio_config(PINS.irq, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
		gpio_irq_config(PINS.irq, GPIO_IRQ_EDGE_RISING, line_irq);
		gpio_irq_enable(PINS.irq);
	}
	ret = bgcom_open();
	if (ret)
		return ret;
	opened = true;
	ret = send_crown_config();
	if (!ret)
		ret = ask_version();
	if (ret)
		return ret;
	if (version.imu_id == IMU_ID && !(version.present & BIT(BG_SENSOR_ACCEL))) {
		int imu_ret = configure_imu();
		if (imu_ret)
			log_printf("bg: no configuration for the motion sensor (%d)\n", imu_ret);
	}
	steps_base += steps.steps;
	steps = (struct bg_steps){ 0 };
	for (unsigned i = 0; !ret && i < BG_SENSORS; i++)
		ret = send_sensor((enum bg_sensor)i);
	if (!ret)
		ret = send_sleep_hint();
	if (ret)
		return ret;
	running = true;
	wake_pin_set(PINS.mpm, WAKE_PIN_HIGH);
	version.name[BG_NAME_MAX - 1] = 0;
	log_printf("bg: %s, imu %02x, sensors %02lx\n", version.name, version.imu_id,
		   (unsigned long)version.present);
	return 0;
}

static void report_crash(void)
{
	struct bgcom_state state;
	if (bgcom_read_state(&state) || !BG_CRASH_EXCEPTION(state.status))
		return;
	log_printf("bg: crashed with exception %lu at %05lx\n",
		   (unsigned long)BG_CRASH_EXCEPTION(state.status),
		   (unsigned long)BG_CRASH_ADDRESS(state.status));
}

static void stop(int error)
{
	if (opened)
		report_crash();
	log_printf("bg: not used (%d)\n", error);
	running = false;
	crown_counts = 0;
	has_accel = false;
	wake_pin_set(PINS.mpm, WAKE_PIN_OFF);
	bgcom_close();
}

static bool bg_init(void)
{
	for (unsigned i = 0; i < BG_SENSORS; i++)
		sensors[i].sensor = (uint8_t)i;
	sensors[BG_SENSOR_STEPS].enabled = sensors[BG_SENSOR_CROWN].enabled = true;
	int ret = start();
	if (ret)
		stop(ret);
	return running;
}

/* One that stopped is started again, but not for ever: each time takes
 * long enough to be seen. */
static void check_running(uint32_t now)
{
	if (now - check_t < CHECK_MS && errors_in_row < ERRORS_MAX)
		return;
	check_t = now;
	if (bg_pil_is_running() && errors_in_row < ERRORS_MAX)
		return;
	stop(-EIO);
	if (restarts >= RESTARTS_MAX)
		return;
	restarts++;
	int ret = start();
	if (ret)
		stop(ret);
}

static void bg_poll(void)
{
	if (!running)
		return;
	uint32_t now = time_ms();
	/* The line stays high for a moment after the last word is read. */
	if (pending || (gpio_get(PINS.irq) && now - read_t >= POLL_MS)) {
		pending = false;
		if (receive())
			pending = true;
	}
	send_unsent();
	check_running(now);
}

static bool bg_can_power_collapse(void)
{
	return !running || (!pending && !has_unsent() && !gpio_get(PINS.irq));
}

static void bg_device_changed(struct device_state now, struct device_state was)
{
	bool new_asleep = now.screen != DEVICE_SCREEN_ON;
	if (new_asleep == asleep)
		return;
	asleep = new_asleep;
	if (running)
		(void)!send_sleep_hint();
}

static uint32_t bg_get_steps(void)
{
	return has_sensor(BG_SENSOR_STEPS) ? steps_base + steps.steps : HUB_NONE;
}

static bool bg_is_walking(void)
{
	return running && steps.walking;
}

static bool bg_take_tilt(void)
{
	bool taken = tilted;
	tilted = false;
	return taken;
}

static bool bg_tilt_set_enabled(bool enabled)
{
	return set_sensor(BG_SENSOR_TILT, enabled, 0);
}

static void bg_accel_set_enabled(bool enabled)
{
	has_accel = false;
	set_sensor(BG_SENSOR_ACCEL, enabled, ACCEL_MS);
}

static bool bg_take_accel(int16_t accel_mg[3])
{
	if (!has_accel)
		return false;
	has_accel = false;
	memcpy(accel_mg, accel.accel_mg, sizeof accel.accel_mg);
	return true;
}

static void bg_compass_set_enabled(bool enabled)
{
	if (enabled == compass_wanted)
		return;
	compass_wanted = enabled;
	if (enabled) {
		/* The calibration is kept from one use to the next. */
		if (compass_ready) {
			compass_restart(&compass);
		} else {
			compass_init(&compass);
			compass.uncorrected = compass_ready = true;
		}
		fusion_init(&fusion);
		field_accuracy = -1;
	}
	set_sensor(BG_SENSOR_MAG, enabled, COMPASS_MS);
}

static int bg_get_heading(float *degrees)
{
	float angles[3];
	if (!compass_wanted || field_accuracy < 0 || !fusion_angles(&fusion, angles))
		return -1;
	*degrees = angles[0];
	return field_accuracy;
}

static void bg_power_down(bool down)
{
	set_sensor(BG_SENSOR_STEPS, !down, 0);
}

/* The bank is the address of a device on the BG's I2C bus, or BANK_SPI for
 * the motion sensor. */
static int bg_raw(uint8_t bank, uint8_t offset, const uint8_t *write_buf, unsigned write_len,
		  uint8_t *read_buf, unsigned read_len)
{
	struct bg_raw_request request = {
		bank, offset, (uint8_t)write_len, (uint8_t)read_len, { 0 }
	};
	if (!running)
		return -ENODEV;
	if (write_len > BG_RAW_WRITE_MAX || read_len > BG_RAW_READ_MAX)
		return -EINVAL;
	if (write_len)
		memcpy(request.data, write_buf, write_len);
	has_raw_reply = false;
	raw_seq = next_seq;
	int ret = send(bank == BANK_SPI ? BG_RAW_SPI : BG_RAW_I2C, &request, sizeof request);
	if (ret)
		return ret;
	if (!wait_for(&has_raw_reply, REPLY_WAIT_MS))
		return -ETIMEDOUT;
	if (!raw_reply.error && read_len)
		memcpy(read_buf, raw_reply.data, read_len);
	return raw_reply.error;
}

static void bg_status(say_fn say)
{
	say("bg: %s, sensors %02lx, imu %02x, line %u\n", running ? version.name : "not running",
	    (unsigned long)version.present, version.imu_id, gpio_get(PINS.irq));
	say("bg: %lu irqs, %lu frames, %lu errors, %lu words dropped, %lu restarts\n",
	    (unsigned long)irqs, (unsigned long)frames, (unsigned long)errors,
	    (unsigned long)decoder.dropped, (unsigned long)restarts);
	say("bg: %lu steps, %s, %lu tilts, %lu crown reports, lux %ld\n",
	    (unsigned long)(steps_base + steps.steps), steps.walking ? "walking" : "still",
	    (unsigned long)tilts, (unsigned long)crown_reports, (long)lux);
	say("bg: accel %d %d %d mg\n", accel.accel_mg[0], accel.accel_mg[1], accel.accel_mg[2]);
	float angles[3] = { -1, 0, 0 };
	if (!compass_wanted)
		return;
	fusion_angles(&fusion, angles);
	say("compass: heading %d, pitch %d, roll %d, accuracy %d, %u bins, field %d %d %d uT\n",
	    (int)angles[0], (int)angles[1], (int)angles[2], field_accuracy,
	    compass_count_bins(&compass), (int)field[0], (int)field[1], (int)field[2]);
}

const struct hub_driver hub_bg = {
	.init = bg_init,
	.poll = bg_poll,
	.get_steps = bg_get_steps,
	.is_walking = bg_is_walking,
	.take_tilt = bg_take_tilt,
	.tilt_set_enabled = bg_tilt_set_enabled,
	.accel_set_enabled = bg_accel_set_enabled,
	.take_accel = bg_take_accel,
	.can_power_collapse = bg_can_power_collapse,
	.device_changed = bg_device_changed,
	.compass_set_enabled = bg_compass_set_enabled,
	.get_heading = bg_get_heading,
	.power_down = bg_power_down,
	.raw = bg_raw,
	.status = bg_status,
};

/* The hub is started before the crown. */
static bool bg_crown_init(void)
{
	return has_sensor(BG_SENSOR_CROWN);
}

static int32_t bg_crown_poll(void)
{
	int32_t counts = crown_counts;
	crown_counts = 0;
	return counts;
}

static void bg_crown_set_asleep(bool is_asleep)
{
	crown_counts = 0;
	set_sensor(BG_SENSOR_CROWN, !is_asleep, 0);
}

static void bg_crown_stats(uint32_t *irq_count, uint32_t *error_count)
{
	*irq_count = irqs;
	*error_count = errors;
}

const struct crown_driver crown_bg = {
	.init = bg_crown_init,
	.poll = bg_crown_poll,
	.set_asleep = bg_crown_set_asleep,
	.stats = bg_crown_stats,
};

/* The hub is started after this. */
static bool bg_light_init(void)
{
	return true;
}

static void bg_light_start(void)
{
	if (light_kept || !has_sensor(BG_SENSOR_LIGHT))
		return;
	has_light = false;
	light_running = !send(BG_LIGHT_START, NULL, 0);
	light_t = time_ms();
}

static int32_t bg_light_finish(void)
{
	if (!has_sensor(BG_SENSOR_LIGHT))
		return -1;
	if (light_kept)
		return has_light ? lux : -1;
	if (!light_running)
		return -1;
	light_running = false;
	uint32_t gone_ms = time_ms() - light_t;
	return wait_for(&has_light, gone_ms < LIGHT_WAIT_MS ? LIGHT_WAIT_MS - gone_ms : 0) ? lux :
											     -1;
}

static void bg_light_keep(bool powered)
{
	if (powered == light_kept)
		return;
	light_kept = powered;
	light_running = has_light = false;
	set_sensor(BG_SENSOR_LIGHT, powered, LIGHT_MS);
}

static void bg_light_command(const char *args, say_fn say)
{
	say("light: lux %ld, kept %u\n", (long)lux, light_kept);
}

const struct light_driver light_bg = {
	.init = bg_light_init,
	.start = bg_light_start,
	.finish = bg_light_finish,
	.keep = bg_light_keep,
	.command = bg_light_command,
};
