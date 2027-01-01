/* The BG's main loop between its faked FIFOs and sensors: what it answers
 * to each command and what it tells the AP by itself. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#define main firmware_main
#include "soc/qcc1110/main.c"
#undef main
#include "check.h"

static uint32_t now, from_ap[512], from_ap_count, from_ap_at;
static struct bg_decoder ap_decoder;
static struct bg_frame events[32];
static unsigned event_count;
static bool undrained, no_room, bmi_ready, suspended, no_deep_sleep;
static int32_t turned;
static unsigned crown_inits, light_starts, updates, config_calls;
static bool crown_asleep, light_on;
static uint8_t i2c_sent[8];
static uint8_t i2c_address;
static char kept_log[300];

uint32_t time_ms(void)
{
	return now;
}

uint32_t irq_get_count(void)
{
	return 0;
}

int spis_send(const uint32_t *words, unsigned count)
{
	if (no_room)
		return -EBUSY;
	for (unsigned i = 0; i < count; i++)
		if (bg_decoder_feed(&ap_decoder, words[i]))
			events[event_count++ % ARRAY_SIZE(events)] = ap_decoder.frame;
	return 0;
}

unsigned spis_receive(uint32_t *words, unsigned count_max)
{
	unsigned count = 0;
	/* One at a time: a frame comes in any pieces. */
	if (from_ap_at < from_ap_count && count_max)
		words[count++] = from_ap[from_ap_at++];
	return count;
}

bool spis_is_drained(void)
{
	return !undrained;
}

bool spis_is_suspended(void)
{
	return suspended;
}

void spis_step_suspend(uint32_t now_t)
{
}

void spis_wake(void)
{
}

void power_init(void)
{
}

bool power_can_sleep_deep(void)
{
	return !no_deep_sleep;
}

uint32_t power_get_deep_sleeps(void)
{
	return 0;
}

uint32_t timer_get_deep_ms(void)
{
	return 0;
}

void spis_init(void)
{
}

void spis_report_crash(unsigned exception, uint32_t address)
{
}

unsigned irq_read_exception(void)
{
	return 0;
}

void spis_poll(void)
{
}

void clk_init(void)
{
}

void timer_init(void)
{
}

void irq_enable(void)
{
}

void irq_disable(void)
{
}

void gpio_set(unsigned gpio, unsigned value)
{
}

void wdt_arm(uint32_t bark_ms, uint32_t bite_ms, void (*bark)(void))
{
}

void timer_sleep(uint32_t duration_ms, enum sleep_depth depth, bool (*is_busy)(void))
{
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	     uint8_t *read_buf, unsigned read_len)
{
	i2c_address = addr;
	memcpy(i2c_sent, write_buf, write_len);
	memset(read_buf, 0x5a, read_len);
	return addr == 0x63 ? -ENODEV : 0;
}

uint8_t bmi26x_get_id(void)
{
	return 0x24;
}

bool bmi26x_is_ready(void)
{
	return bmi_ready;
}

int bmi26x_load_config(unsigned offset, const uint8_t *data, unsigned length)
{
	config_calls++;
	bmi_ready = offset + length == BG_IMU_CONFIG_LENGTH;
	return 0;
}

int bmi26x_read_reg(uint8_t reg, uint8_t *buf, unsigned length)
{
	memset(buf, reg, length);
	return 0;
}

int bmi26x_write_reg(uint8_t reg, const uint8_t *data, unsigned length)
{
	return -EIO;
}

void motion_init(void)
{
}

bool motion_has_compass(void)
{
	return true;
}

void motion_update(void)
{
	updates++;
}

void motion_poll(uint32_t now_t)
{
}

unsigned log_peek(char *text, unsigned size)
{
	unsigned length = (unsigned)strlen(kept_log);
	length = length < size ? length : size;
	memcpy(text, kept_log, length);
	return length;
}

void log_drop(unsigned count)
{
	memmove(kept_log, kept_log + count, strlen(kept_log) + 1 - count);
}

static bool fake_crown_init(void)
{
	crown_inits++;
	return true;
}

static int32_t fake_crown_poll(void)
{
	int32_t counts = turned;
	turned = 0;
	return counts;
}

static void fake_crown_set_asleep(bool asleep)
{
	crown_asleep = asleep;
}

const struct crown_driver crown_pat9126 = { .init = fake_crown_init,
					    .poll = fake_crown_poll,
					    .set_asleep = fake_crown_set_asleep };

static bool fake_light_init(void)
{
	return true;
}

static void fake_light_start(void)
{
	light_starts++;
}

static int32_t fake_light_finish(void)
{
	return 55;
}

static void fake_light_keep(bool powered)
{
	light_on = powered;
}

const struct light_driver light_ltr308 = { .init = fake_light_init,
					   .start = fake_light_start,
					   .finish = fake_light_finish,
					   .keep = fake_light_keep };

static void command(enum bg_type type, uint8_t seq, const void *payload, uint16_t length)
{
	from_ap_at = 0;
	event_count = 0;
	from_ap_count = (uint32_t)bg_frame_encode(from_ap, (struct bg_header){ type, seq, length },
						  payload);
	receive();
}

static void test_link(void)
{
	struct bg_version reply;
	light_ready = true;
	/* Nothing by itself before the AP has said that it listens. */
	strcpy(kept_log, "started\n");
	turned = 3;
	poll_crown();
	send_log();
	CHECK(!event_count);

	CHECK(!boot_get_arg("androidboot.ots="));
	command(BG_CROWN_CFG, 1, &(struct bg_crown_cfg){ "1x5a" }, sizeof(struct bg_crown_cfg));
	CHECK(crown_inits == 1 && !strcmp(boot_get_arg("androidboot.ots="), "1x5a"));
	command(BG_CROWN_CFG, 2, &(struct bg_crown_cfg){ "" }, sizeof(struct bg_crown_cfg));
	CHECK(crown_inits == 1);
	command(BG_PING, 9, NULL, 0);
	CHECK(event_count == 1 && events[0].header.type == BG_VERSION && events[0].header.seq == 9);
	bg_frame_read(&events[0], &reply, sizeof reply);
	CHECK(reply.protocol == BG_PROTO_VERSION && reply.imu_id == 0x24 &&
	      !strcmp(reply.name, "hoki-mcu"));
	CHECK(reply.present == (BIT(BG_SENSOR_CROWN) | BIT(BG_SENSOR_LIGHT) | BIT(BG_SENSOR_MAG)));
	send_log();
	CHECK(event_count == 2 && events[1].header.type == BG_LOG && events[1].header.length == 8 &&
	      !kept_log[0]);
}

static void test_crown(void)
{
	struct bg_crown_delta delta;
	event_count = 0;
	/* Added up while the AP has something to read. */
	undrained = true;
	for (unsigned i = 0; i < 5; i++) {
		turned = -10;
		poll_crown();
	}
	CHECK(!event_count);
	undrained = false;
	no_room = true;
	poll_crown();
	no_room = false;
	poll_crown();
	bg_frame_read(&events[0], &delta, sizeof delta);
	CHECK(event_count == 1 && events[0].header.type == BG_CROWN_DELTA && delta.counts == -50);
	poll_crown();
	CHECK(event_count == 1);
	command(BG_SET_SENSOR, 0, &(struct bg_set_sensor){ BG_SENSOR_CROWN, 0, 0 }, 4);
	CHECK(crown_asleep);
	command(BG_SET_SENSOR, 0, &(struct bg_set_sensor){ BG_SENSORS, 1, 0 }, 4);
}

static void test_light(void)
{
	command(BG_LIGHT_START, 0, NULL, 0);
	command(BG_LIGHT_START, 0, NULL, 0);
	CHECK(light_starts == 1);
	now += LIGHT_MS - 1;
	poll_light(now);
	CHECK(!event_count);
	now++;
	poll_light(now);
	CHECK(event_count == 1 && events[0].header.type == BG_LIGHT);
	poll_light(now);
	CHECK(event_count == 1);
	command(BG_SET_SENSOR, 0, &(struct bg_set_sensor){ BG_SENSOR_LIGHT, 1, 250 }, 4);
	now += 250;
	poll_light(now);
	poll_light(now);
	CHECK(light_on && event_count == 1);
	command(BG_SET_SENSOR, 0, &(struct bg_set_sensor){ BG_SENSOR_LIGHT, 0, 0 }, 4);
	CHECK(!light_on);
}

static struct bg_raw_reply ask_raw(enum bg_type type, struct bg_raw_request request)
{
	struct bg_raw_reply reply = { 0 };
	command(type, 77, &request, sizeof request);
	CHECK(event_count == 1 && events[0].header.type == BG_RAW_REPLY &&
	      events[0].header.seq == 77);
	bg_frame_read(&events[0], &reply, sizeof reply);
	return reply;
}

static void test_raw(void)
{
	struct bg_raw_reply reply =
		ask_raw(BG_RAW_I2C, (struct bg_raw_request){ 0x15, 2, 1, 4, { 9 } });
	CHECK(!reply.error && reply.data[3] == 0x5a && !reply.data[4] && i2c_address == 0x15 &&
	      i2c_sent[0] == 2 && i2c_sent[1] == 9);
	CHECK(ask_raw(BG_RAW_I2C, (struct bg_raw_request){ .address = 0x63 }).error == -ENODEV);
	reply = ask_raw(BG_RAW_SPI, (struct bg_raw_request){ .reg = 3, .read_len = 32 });
	CHECK(!reply.error && reply.data[31] == 3);
	CHECK(ask_raw(BG_RAW_SPI, (struct bg_raw_request){ .write_len = 1 }).error == -EIO);
	CHECK(ask_raw(BG_RAW_I2C, (struct bg_raw_request){ .read_len = 33 }).error == -EINVAL);
	CHECK(ask_raw(BG_RAW_I2C, (struct bg_raw_request){ .write_len = 17 }).error == -EINVAL);
}

static void test_config(void)
{
	struct bg_imu_config chunk = { .offset = 0, .length = 64 };
	command(BG_IMU_CONFIG, 1, &chunk, sizeof chunk);
	CHECK(config_calls == 1 && !event_count);
	chunk.offset = 4032;
	chunk.length = 65;
	command(BG_IMU_CONFIG, 1, &chunk, sizeof chunk);
	CHECK(config_calls == 1);
	chunk.length = 52;
	command(BG_IMU_CONFIG, 1, &chunk, sizeof chunk);
	struct bg_version reply;
	bg_frame_read(&events[0], &reply, sizeof reply);
	CHECK(config_calls == 2 && event_count == 1 && (reply.present & 7) == 7);
}

static void test_sleep(void)
{
	CHECK(choose_sleep_ms() == SLEEP_AWAKE_MS);
	updates = 0;
	command(BG_SLEEP_HINT, 0, &(struct bg_sleep_hint){ .asleep = 1 }, 4);
	CHECK(wants.asleep && updates == 1);
	/* Soon again to suspend the slave, and deep only after that. */
	CHECK(choose_sleep_ms() == SLEEP_CLOSING_MS && choose_sleep_depth() == SLEEP_LIGHT);
	suspended = true;
	CHECK(choose_sleep_ms() == SLEEP_ASLEEP_MS && choose_sleep_depth() == SLEEP_DEEP);
	strcpy(kept_log, "asleep\n");
	send_log();
	CHECK(!event_count && kept_log[0]);
	command(BG_SET_SENSOR, 0, &(struct bg_set_sensor){ BG_SENSOR_STEPS, 1, 0 }, 4);
	CHECK(choose_sleep_ms() == SLEEP_SAMPLES_MS && choose_sleep_depth() == SLEEP_DEEP);
	/* Soon again to let go of the line, unless the AP does not come. */
	undrained = true;
	sent_t = now;
	CHECK(choose_sleep_ms() == SLEEP_LINE_MS);
	now += LINE_FAST_MS;
	CHECK(choose_sleep_ms() == SLEEP_SAMPLES_MS);
	undrained = false;
}

static void test_sleep_depth(void)
{
	static const enum bg_sensor busy[] = { BG_SENSOR_MAG, BG_SENSOR_ACCEL, BG_SENSOR_LIGHT };

	for (unsigned i = 0; i < ARRAY_SIZE(busy); i++) {
		wants.enabled[busy[i]] = true;
		CHECK(choose_sleep_depth() == SLEEP_LIGHT);
		wants.enabled[busy[i]] = false;
	}
	CHECK(choose_sleep_depth() == SLEEP_DEEP);
	light_measuring = true;
	CHECK(choose_sleep_depth() == SLEEP_LIGHT);
	light_measuring = false;
	no_deep_sleep = true;
	CHECK(choose_sleep_depth() == SLEEP_LIGHT);
	no_deep_sleep = false;
	suspended = false;
	wants.asleep = false;
	CHECK(choose_sleep_depth() == SLEEP_LIGHT && choose_sleep_ms() == SLEEP_AWAKE_MS);
}

int main(void)
{
	bg_decoder_init(&decoder);
	bg_decoder_init(&ap_decoder);
	test_link();
	test_crown();
	test_light();
	test_raw();
	test_config();
	test_sleep();
	test_sleep_depth();
	printf("bg_main_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
