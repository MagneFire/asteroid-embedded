/* The BG hub against a faked BG behind the FIFOs: the start, each event,
 * the crown, light and compass, and a BG that stops. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "sensors/hub_bg.c"
#include "check.h"

static const struct board test_board = { .hub_pins = { .irq = 43, .mpm = 22 } };
const struct board *board = &test_board;

static uint32_t now, to_host[1024], to_host_count, feeds;
static struct bg_decoder bg_decoder;
static bool line, irq_enabled, alive, bus_open;
static int boot_result, state_result;
static unsigned boots, config_bytes, fed_since;
static enum wake_pin_level wake_level;
static const char *ots = "1x5a1234567";
static char said[2048], logged[2048];

/* How the faked BG behaves, and what it was told. */
static struct {
	bool mute, no_config_file, wrong_config, full;
	uint32_t present;
	uint8_t imu_id;
} peer;

static uint8_t file[BG_IMU_CONFIG_LENGTH];
static struct bg_set_sensor told[BG_SENSORS];
static struct bg_raw_request raw_request;
static char crown_ots[BG_OTS_MAX + 1];
static bool told_asleep;
static unsigned light_starts, set_count;
static int32_t raw_error, light_answer = 321;

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t duration_ms)
{
	now += duration_ms;
	fed_since += duration_ms;
	CHECK(fed_since < 2000);
}

void wdt_feed(void)
{
	feeds++;
	fed_since = 0;
}

unsigned gpio_get(unsigned gpio)
{
	CHECK(gpio == 43);
	return line;
}

void gpio_irq_config(unsigned gpio, unsigned type, void (*irq_fn)(unsigned gpio))
{
	CHECK(gpio == 43 && type == GPIO_IRQ_EDGE_RISING && irq_fn == line_irq);
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	irq_enabled = enabled;
}

void gpio_irq_ack(unsigned gpio)
{
	CHECK(gpio == 43);
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	CHECK(pin == 22);
	wake_level = level;
}

const char *boot_get_arg(const char *key)
{
	CHECK(!strcmp(key, "androidboot.ots="));
	return ots;
}

void log_printf(const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	vsnprintf(logged, sizeof logged, fmt, args);
	va_end(args);
}

static void say(const char *fmt, ...)
{
	size_t used = strlen(said);
	va_list args;
	va_start(args, fmt);
	vsnprintf(said + used, sizeof said - used, fmt, args);
	va_end(args);
}

int firmware_read_from(const char *part, const char *path, uint32_t off, void *buf, uint32_t len)
{
	CHECK(!strcmp(part, "modem") && !strcmp(path, "/image/bg-wear.b02") && off == 0x10ddc &&
	      len == 4084);
	if (peer.no_config_file)
		return -ENODEV;
	memcpy(buf, file, len);
	return (int)len;
}

uint32_t crc32(uint32_t crc, const void *buf, uint32_t len)
{
	CHECK(!crc && len == 4084);
	return peer.wrong_config ? 1 : 0xcc7e5081u;
}

int bg_pil_boot(void)
{
	boots++;
	alive = !boot_result;
	to_host_count = 0;
	bg_decoder_init(&bg_decoder);
	memset(told, 0, sizeof told);
	config_bytes = 0;
	return boot_result;
}

bool bg_pil_is_running(void)
{
	return alive;
}

int bgcom_open(void)
{
	bus_open = true;
	return 0;
}

void bgcom_close(void)
{
	bus_open = false;
}

static void put(enum bg_type type, uint8_t seq, const void *payload, uint16_t length)
{
	int count = bg_frame_encode(to_host + to_host_count,
				    (struct bg_header){ type, seq, length }, payload);
	to_host_count += (uint32_t)count;
	line = true;
	line_irq(43);
}

static void put_version(uint8_t seq)
{
	struct bg_version reply = { .protocol = BG_PROTO_VERSION,
				    .imu_id = peer.imu_id,
				    .present = peer.present,
				    .name = "test" };
	if (config_bytes == BG_IMU_CONFIG_LENGTH)
		reply.present |= 7;
	put(BG_VERSION, seq, &reply, sizeof reply);
}

static void handle(const struct bg_frame *frame)
{
	struct bg_raw_reply reply = { .error = raw_error, .data = { 1, 2, 3 } };
	const struct bg_light light = { light_answer };
	struct bg_set_sensor sensor;
	struct bg_sleep_hint hint;
	struct bg_imu_config config;
	switch (frame->header.type) {
	case BG_PING:
		put_version(frame->header.seq);
		break;
	case BG_SET_SENSOR:
		bg_frame_read(frame, &sensor, sizeof sensor);
		CHECK(sensor.sensor < BG_SENSORS);
		told[sensor.sensor] = sensor;
		set_count++;
		break;
	case BG_CROWN_CFG:
		bg_frame_read(frame, crown_ots, BG_OTS_MAX);
		break;
	case BG_LIGHT_START:
		light_starts++;
		put(BG_LIGHT, 0, &light, sizeof light);
		break;
	case BG_RAW_I2C:
	case BG_RAW_SPI:
		bg_frame_read(frame, &raw_request, sizeof raw_request);
		put(BG_RAW_REPLY, (uint8_t)(frame->header.seq - 1), &reply, sizeof reply);
		reply.data[0] = frame->header.type;
		put(BG_RAW_REPLY, frame->header.seq, &reply, sizeof reply);
		break;
	case BG_SLEEP_HINT:
		bg_frame_read(frame, &hint, sizeof hint);
		told_asleep = hint.asleep;
		break;
	case BG_IMU_CONFIG:
		bg_frame_read(frame, &config, sizeof config);
		CHECK(config.offset == config_bytes &&
		      !memcmp(config.data, file + config.offset, config.length));
		config_bytes += config.length;
		if (config_bytes == BG_IMU_CONFIG_LENGTH)
			put_version(frame->header.seq);
		break;
	default:
		CHECKF(false, "command %u", frame->header.type);
	}
}

int bgcom_read_state(struct bgcom_state *state)
{
	CHECK(bus_open);
	*state = (struct bgcom_state){ 0xf8000000, to_host_count, peer.full ? 0 : BG_FIFO_WORDS };
	return alive ? state_result : -ETIMEDOUT;
}

int bgcom_read_fifo(uint32_t *words, uint32_t count)
{
	CHECK(count == to_host_count);
	memcpy(words, to_host, count * 4);
	to_host_count = 0;
	line = false;
	return 0;
}

int bgcom_write_fifo(const uint32_t *words, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++)
		if (bg_decoder_feed(&bg_decoder, words[i]) && !peer.mute)
			handle(&bg_decoder.frame);
	return 0;
}

static void test_no_bg(void)
{
	light_bg.init();
	light_bg.start();
	CHECK(light_bg.finish() == -1);
	boot_result = -ENODEV;
	CHECK(!hub_bg.init() && boots == 1 && !crown_bg.init());
	hub_bg.poll();
	now += 5000;
	hub_bg.poll();
	CHECK(boots == 1 && hub_bg.get_steps() == HUB_NONE && hub_bg.can_power_collapse());
	CHECK(hub_bg.raw(0x15, 0, NULL, 0, NULL, 0) == -ENODEV);
	light_bg.start();
	CHECK(light_bg.finish() == -1);
	/* The rest of the watch goes on, so nothing here may be asked again. */
	CHECK(hub_bg.tilt_set_enabled(false));
	hub_bg.status(say);
	CHECK(strstr(said, "not running"));

	boot_result = 0;
	peer.mute = true;
	uint32_t start_t = now;
	CHECK(!hub_bg.init() && now - start_t < 1500 && !bus_open);
	peer.mute = false;
	peer.full = true;
	CHECK(!hub_bg.init() && !bus_open);
	peer.full = false;
}

static void test_start(void)
{
	peer.present = BIT(BG_SENSOR_CROWN) | BIT(BG_SENSOR_LIGHT) | BIT(BG_SENSOR_MAG);
	peer.imu_id = 0x24;
	peer.no_config_file = true;
	CHECK(hub_bg.init() && crown_bg.init() && hub_bg.get_steps() == HUB_NONE);
	peer.no_config_file = false;
	peer.wrong_config = true;
	CHECK(hub_bg.init() && !config_bytes);
	peer.wrong_config = false;
	CHECK(hub_bg.init() && config_bytes == 4084 && !hub_bg.get_steps());
	CHECK(!strcmp(crown_ots, ots) && irq_enabled && wake_level == WAKE_PIN_HIGH);
	CHECK(told[BG_SENSOR_STEPS].enabled && told[BG_SENSOR_CROWN].enabled &&
	      !told[BG_SENSOR_TILT].enabled && !told[BG_SENSOR_ACCEL].enabled);
}

static void poll_all(void)
{
	hub_bg.poll();
	CHECK(!line && hub_bg.can_power_collapse());
}

static void test_events(void)
{
	struct bg_crown_delta turn = { 5 };
	put(BG_CROWN_DELTA, 0, &turn, sizeof turn);
	turn.counts = -7;
	put(BG_CROWN_DELTA, 1, &turn, sizeof turn);
	CHECK(!hub_bg.can_power_collapse());
	poll_all();
	CHECK(crown_bg.poll() == -2 && !crown_bg.poll());

	const struct bg_steps walk = { .steps = 42, .walking = 1 };
	put(BG_STEPS, 0, &walk, sizeof walk);
	/* The edge can be lost in a deep sleep, the level is not. */
	pending = false;
	now += 10;
	poll_all();
	CHECK(hub_bg.get_steps() == 42 && hub_bg.is_walking());

	CHECK(!hub_bg.take_tilt() && hub_bg.tilt_set_enabled(true) && told[BG_SENSOR_TILT].enabled);
	put(BG_WRIST_TILT, 0, &(struct bg_wrist_tilt){ 1 }, 4);
	poll_all();
	CHECK(hub_bg.take_tilt() && !hub_bg.take_tilt());

	int16_t value[3] = { 0 };
	hub_bg.accel_set_enabled(true);
	CHECK(told[BG_SENSOR_ACCEL].enabled && told[BG_SENSOR_ACCEL].period_ms == 100);
	put(BG_ACCEL, 0, &(struct bg_accel){ { 1, -2, 1000 }, 0 }, sizeof(struct bg_accel));
	poll_all();
	CHECK(hub_bg.take_accel(value) && value[1] == -2 && value[2] == 1000 &&
	      !hub_bg.take_accel(value));

	put(BG_LOG, 0, "one\nha", 6);
	poll_all();
	CHECK(!strcmp(logged, "bg: one\n"));
	put(BG_LOG, 0, "lf\n", 3);
	poll_all();
	CHECK(!strcmp(logged, "bg: half\n"));

	hub_bg.device_changed((struct device_state){ .screen = DEVICE_SCREEN_AMBIENT },
			      (struct device_state){ .screen = DEVICE_SCREEN_ON });
	CHECK(told_asleep);
	crown_bg.set_asleep(true);
	CHECK(!told[BG_SENSOR_CROWN].enabled);
	hub_bg.power_down(true);
	CHECK(!told[BG_SENSOR_STEPS].enabled);
	hub_bg.power_down(false);
	crown_bg.set_asleep(false);
}

static void check_retry(void)
{
	unsigned before = set_count;
	peer.full = false;
	CHECK(!hub_bg.can_power_collapse());
	poll_all();
	CHECK(set_count == before + 1);
	poll_all();
	CHECK(set_count == before + 1);
}

static void test_retry(void)
{
	unsigned boots_before = boots;
	peer.full = true;
	hub_bg.accel_set_enabled(false);
	CHECK(told[BG_SENSOR_ACCEL].enabled);
	check_retry();
	CHECK(!told[BG_SENSOR_ACCEL].enabled);

	peer.full = true;
	hub_bg.compass_set_enabled(true);
	check_retry();
	CHECK(told[BG_SENSOR_MAG].enabled && told[BG_SENSOR_MAG].period_ms == 20);
	hub_bg.compass_set_enabled(false);

	peer.full = true;
	crown_bg.set_asleep(true);
	check_retry();
	CHECK(!told[BG_SENSOR_CROWN].enabled);
	crown_bg.set_asleep(false);

	peer.full = true;
	light_bg.keep(true);
	check_retry();
	CHECK(told[BG_SENSOR_LIGHT].enabled);
	light_bg.keep(false);

	const struct device_state awake = { .screen = DEVICE_SCREEN_ON },
				  ambient = { .screen = DEVICE_SCREEN_AMBIENT };
	peer.full = true;
	hub_bg.device_changed(awake, ambient);
	CHECK(told_asleep && !hub_bg.can_power_collapse());
	peer.full = false;
	poll_all();
	CHECK(!told_asleep);
	hub_bg.device_changed(ambient, awake);
	CHECK(told_asleep && boots == boots_before);
}

static void test_light(void)
{
	light_bg.start();
	CHECK(light_starts == 1 && light_bg.finish() == 321 && light_bg.finish() == -1);
	light_bg.keep(true);
	CHECK(told[BG_SENSOR_LIGHT].enabled && light_bg.finish() == -1);
	light_bg.start();
	CHECK(light_starts == 1);
	put(BG_LIGHT, 0, &(struct bg_light){ 77 }, 4);
	poll_all();
	CHECK(light_bg.finish() == 77 && light_bg.finish() == 77);
	light_bg.keep(false);
	CHECK(!told[BG_SENSOR_LIGHT].enabled);
	/* No answer costs no more than a conversion should take. */
	peer.mute = true;
	light_bg.start();
	uint32_t start_t = now;
	CHECK(light_bg.finish() == -1 && now - start_t <= LIGHT_WAIT_MS + 1);
	peer.mute = false;
}

static void test_raw(void)
{
	uint8_t data[3] = { 0 };
	const uint8_t value = 9;
	CHECK(!hub_bg.raw(0x15, 0x20, &value, 1, data, 3));
	CHECK(raw_request.address == 0x15 && raw_request.reg == 0x20 &&
	      raw_request.write_len == 1 && raw_request.data[0] == 9 && raw_request.read_len == 3);
	/* The answer to an earlier request does not count. */
	CHECK(data[0] == BG_RAW_I2C && data[2] == 3);
	CHECK(!hub_bg.raw(0xff, 0, NULL, 0, data, 1) && data[0] == BG_RAW_SPI);
	raw_error = -ENODEV;
	CHECK(hub_bg.raw(0x63, 0, NULL, 0, data, 1) == -ENODEV);
	raw_error = 0;
	CHECK(hub_bg.raw(0x63, 0, NULL, 0, data, BG_RAW_READ_MAX + 1) == -EINVAL);
}

static void test_compass(void)
{
	float degrees;
	CHECK(hub_bg.get_heading(&degrees) == -1);
	hub_bg.compass_set_enabled(true);
	CHECK(told[BG_SENSOR_MAG].enabled && told[BG_SENSOR_MAG].period_ms == 20);
	/* Flat, with north toward the top. */
	const struct bg_mag still = { .field = { 0, 150, -250 },
				      .accel_mg = { 0, 0, 1000 },
				      .has_motion = 1 };
	for (unsigned i = 0; i < 50; i++) {
		put(BG_MAG, 0, &still, sizeof still);
		poll_all();
	}
	CHECK(hub_bg.get_heading(&degrees) >= 0 && (degrees < 5 || degrees > 355));
	CHECK(field[1] > 20 && field[1] < 25);
	hub_bg.compass_set_enabled(false);
	CHECK(!told[BG_SENSOR_MAG].enabled && hub_bg.get_heading(&degrees) == -1);
}

static void test_restart(void)
{
	unsigned before = boots;
	alive = false;
	now += CHECK_MS;
	hub_bg.poll();
	/* All that was set is set again, and no step is lost. */
	CHECK(boots == before + 1 && told[BG_SENSOR_TILT].enabled && told_asleep);
	CHECK(hub_bg.get_steps() == 42);
	put(BG_STEPS, 0, &(struct bg_steps){ .steps = 8 }, sizeof(struct bg_steps));
	poll_all();
	CHECK(hub_bg.get_steps() == 50);

	/* It answers no more though its lines say that it runs. */
	state_result = -ETIMEDOUT;
	line_irq(43);
	for (unsigned i = 0; i < 10; i++)
		hub_bg.poll();
	CHECK(boots == before + 2 && !bus_open && wake_level == WAKE_PIN_OFF);
	state_result = 0;
	now += 100000;
	hub_bg.poll();
	CHECK(boots == before + 2 && hub_bg.can_power_collapse());
}

int main(void)
{
	for (unsigned i = 0; i < sizeof file; i++)
		file[i] = (uint8_t)(i * 7 + i / 256);
	test_no_bg();
	test_start();
	test_events();
	test_retry();
	test_light();
	test_raw();
	test_compass();
	test_restart();
	printf("hub_bg_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
