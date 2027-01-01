/* hoki's BG coprocessor: it has the crown and the sensors, and tells the
 * AP about them through its FIFOs. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "bg.h"
#include "bmi26x.h"

#define WDT_BARK_MS         7000
#define WDT_BITE_MS         250
#define LIGHT_MS            215
#define LIGHT_PERIOD_MIN_MS 100
#define SLEEP_AWAKE_MS      50
#define SLEEP_SAMPLES_MS    60
#define SLEEP_COMPASS_MS    10
#define SLEEP_ASLEEP_MS     500
#define SLEEP_LINE_MS       5
#define SLEEP_CLOSING_MS    10
#define SLEEP_LINE_LONG_MS  100
/* The AP takes this long at most to answer the line unless it is stuck. */
#define LINE_FAST_MS  500
#define RECEIVE_WORDS 32
#define BUS_HZ        400000
/* Behind r0 to r3, r12 and lr. */
#define STACKED_PC 6

static const struct board bg_board = {
	.name = "hoki-mcu",
	.crown_pins = { .i2c = { .addr = 0x75 }, .irq = PAD_CROWN_IRQ },
	/* The vendor's scale for a sensor without a calibration. */
	.light_pins = { .i2c = { .addr = 0x53 }, .cal_default = 2680 },
	.mag_i2c = { .addr = 0x0c },
};
const struct board *board = &bg_board;

struct bg_wants wants;

static struct bg_decoder decoder;
static char crown_ots[BG_OTS_MAX + 1];
static bool linked, crown_ready, light_ready, light_measuring;
static uint8_t event_seq;
static int32_t crown_counts;
static uint32_t light_t, sent_t, pass_irqs;

int main(void);

const char *boot_get_arg(const char *key)
{
	return crown_ots[0] ? crown_ots : NULL;
}

void soc_fail(const uint32_t *frame)
{
	irq_disable();
	spis_report_crash(irq_read_exception(), frame[STACKED_PC]);
	gpio_set(PAD_CRASHED, 1);
	/* The watchdog ends it, unless the AP resets the chip first. */
	for (;;)
		;
}

static int send_frame(struct bg_header header, const void *payload)
{
	uint32_t words[BG_FRAME_WORDS_MAX];
	int count = bg_frame_encode(words, header, payload);
	if (count < 0)
		return count;
	int ret = spis_send(words, (unsigned)count);
	if (!ret)
		sent_t = time_ms();
	return ret;
}

int bg_send_event(enum bg_type type, const void *payload, uint16_t length)
{
	if (!linked)
		return -EBUSY;
	int ret = send_frame((struct bg_header){ type, event_seq, length }, payload);
	if (!ret)
		event_seq++;
	return ret;
}

static void send_version(uint8_t seq)
{
	struct bg_version version = {
		.protocol = BG_PROTO_VERSION,
		.imu_id = bmi26x_get_id(),
		.present = (crown_ready ? BIT(BG_SENSOR_CROWN) : 0) |
			   (light_ready ? BIT(BG_SENSOR_LIGHT) : 0) |
			   (motion_has_compass() ? BIT(BG_SENSOR_MAG) : 0) |
			   (bmi26x_is_ready() ? BIT(BG_SENSOR_ACCEL) | BIT(BG_SENSOR_STEPS) |
							BIT(BG_SENSOR_TILT) :
						0),
		.name = VERSION_NAME,
	};
	if (send_frame((struct bg_header){ BG_VERSION, seq, sizeof version }, &version))
		log_printf("link: no room for the version\n");
}

static int spi_request(const struct bg_raw_request *request, uint8_t *data)
{
	int ret = 0;
	if (request->write_len)
		ret = bmi26x_write_reg(request->reg, request->data, request->write_len);
	if (!ret && request->read_len)
		ret = bmi26x_read_reg(request->reg, data, request->read_len);
	return ret;
}

static int i2c_request(const struct bg_raw_request *request, uint8_t *data)
{
	uint8_t bytes[1 + BG_RAW_WRITE_MAX] = { request->reg };
	memcpy(bytes + 1, request->data, request->write_len);
	return i2c_xfer(0, request->address, bytes, 1u + request->write_len, data,
			request->read_len);
}

static void answer_raw(const struct bg_frame *frame)
{
	struct bg_raw_request request;
	struct bg_raw_reply reply = { 0 };
	bg_frame_read(frame, &request, sizeof request);
	if (request.write_len > BG_RAW_WRITE_MAX || request.read_len > BG_RAW_READ_MAX)
		reply.error = -EINVAL;
	else if (frame->header.type == BG_RAW_SPI)
		reply.error = spi_request(&request, reply.data);
	else
		reply.error = i2c_request(&request, reply.data);
	if (send_frame((struct bg_header){ BG_RAW_REPLY, frame->header.seq, sizeof reply }, &reply))
		log_printf("link: no room for a reply\n");
}

static void set_sensor(const struct bg_frame *frame)
{
	struct bg_set_sensor request;
	bg_frame_read(frame, &request, sizeof request);
	if (request.sensor >= BG_SENSORS)
		return;
	wants.enabled[request.sensor] = request.enabled;
	wants.period_ms[request.sensor] = request.period_ms;
	if (request.sensor == BG_SENSOR_CROWN && crown_ready)
		crown_pat9126.set_asleep(!request.enabled);
	else if (request.sensor == BG_SENSOR_LIGHT && light_ready)
		light_ltr308.keep(request.enabled);
	motion_update();
}

static void start_crown(const struct bg_frame *frame)
{
	struct bg_crown_cfg request;
	bg_frame_read(frame, &request, sizeof request);
	memcpy(crown_ots, request.ots, BG_OTS_MAX);
	if (!crown_ready)
		crown_ready = crown_pat9126.init();
}

static void start_light(uint32_t now)
{
	if (!light_ready || light_measuring || wants.enabled[BG_SENSOR_LIGHT])
		return;
	light_ltr308.start();
	light_measuring = true;
	light_t = now;
}

static void load_config(const struct bg_frame *frame)
{
	struct bg_imu_config request;
	bg_frame_read(frame, &request, sizeof request);
	int ret = request.length > sizeof request.data ?
			  -EINVAL :
			  bmi26x_load_config(request.offset, request.data, request.length);
	if (ret)
		log_printf("motion: configuration at %u failed (%d)\n", request.offset, ret);
	if (request.offset + request.length < BG_IMU_CONFIG_LENGTH)
		return;
	motion_update();
	send_version(frame->header.seq);
}

static void set_asleep(const struct bg_frame *frame)
{
	struct bg_sleep_hint request;
	bg_frame_read(frame, &request, sizeof request);
	if (wants.asleep && !request.asleep)
		log_printf("power: %u deep sleeps, %u ms\n", (unsigned)power_get_deep_sleeps(),
			   (unsigned)timer_get_deep_ms());
	wants.asleep = request.asleep;
	motion_update();
}

static void handle(const struct bg_frame *frame, uint32_t now)
{
	switch (frame->header.type) {
	case BG_PING:
		linked = true;
		send_version(frame->header.seq);
		break;
	case BG_SET_SENSOR:
		set_sensor(frame);
		break;
	case BG_CROWN_CFG:
		start_crown(frame);
		break;
	case BG_LIGHT_START:
		start_light(now);
		break;
	case BG_RAW_I2C:
	case BG_RAW_SPI:
		answer_raw(frame);
		break;
	case BG_SLEEP_HINT:
		set_asleep(frame);
		break;
	case BG_IMU_CONFIG:
		load_config(frame);
		break;
	default:
		break;
	}
}

static void receive(void)
{
	uint32_t words[RECEIVE_WORDS];
	unsigned count;
	while ((count = spis_receive(words, RECEIVE_WORDS))) {
		for (unsigned i = 0; i < count; i++)
			if (bg_decoder_feed(&decoder, words[i]))
				handle(&decoder.frame, time_ms());
		wdt_feed();
	}
}

/* Turns add up here while the AP has not read the last ones. */
static void poll_crown(void)
{
	if (!crown_ready)
		return;
	crown_counts += crown_pat9126.poll();
	if (!crown_counts || !spis_is_drained())
		return;
	struct bg_crown_delta event = { crown_counts };
	if (!bg_send_event(BG_CROWN_DELTA, &event, sizeof event))
		crown_counts = 0;
}

static void poll_light(uint32_t now)
{
	struct bg_light event;
	if (light_measuring && now - light_t >= LIGHT_MS) {
		event.lux = light_ltr308.finish();
		light_measuring = false;
		(void)!bg_send_event(BG_LIGHT, &event, sizeof event);
	}
	uint32_t period_ms = wants.period_ms[BG_SENSOR_LIGHT];
	if (period_ms < LIGHT_PERIOD_MIN_MS)
		period_ms = LIGHT_PERIOD_MIN_MS;
	if (!light_ready || !wants.enabled[BG_SENSOR_LIGHT] || now - light_t < period_ms)
		return;
	light_t = now;
	event.lux = light_ltr308.finish();
	if (event.lux >= 0)
		(void)!bg_send_event(BG_LIGHT, &event, sizeof event);
}

static void send_log(void)
{
	char text[BG_PAYLOAD_MAX];
	if (!linked || wants.asleep || !spis_is_drained())
		return;
	unsigned count = log_peek(text, sizeof text);
	if (count && !bg_send_event(BG_LOG, text, (uint16_t)count))
		log_drop(count);
}

static bool has_work(void)
{
	return irq_get_count() != pass_irqs;
}

/* These all need the AP or the buses again soon. */
static bool can_sleep_deep(void)
{
	return power_can_sleep_deep() && wants.asleep && !light_measuring &&
	       !wants.enabled[BG_SENSOR_LIGHT] && !wants.enabled[BG_SENSOR_MAG] &&
	       !wants.enabled[BG_SENSOR_ACCEL];
}

static enum sleep_depth choose_sleep_depth(void)
{
	return can_sleep_deep() && spis_is_suspended() ? SLEEP_DEEP : SLEEP_LIGHT;
}

static uint32_t choose_sleep_ms(void)
{
	uint32_t sleep_ms = wants.asleep ? SLEEP_ASLEEP_MS : SLEEP_AWAKE_MS;
	if (wants.enabled[BG_SENSOR_MAG])
		sleep_ms = SLEEP_COMPASS_MS;
	else if (wants.asleep && (wants.enabled[BG_SENSOR_STEPS] || wants.enabled[BG_SENSOR_TILT]))
		sleep_ms = SLEEP_SAMPLES_MS;
	if (spis_is_drained())
		return can_sleep_deep() && !spis_is_suspended() ? SLEEP_CLOSING_MS : sleep_ms;
	uint32_t line_ms = time_ms() - sent_t < LINE_FAST_MS ? SLEEP_LINE_MS : SLEEP_LINE_LONG_MS;
	return line_ms < sleep_ms ? line_ms : sleep_ms;
}

int main(void)
{
	clk_init();
	timer_init();
	power_init();
	irq_enable();
	spis_init();
	wdt_arm(WDT_BARK_MS, WDT_BITE_MS, NULL);
	bg_decoder_init(&decoder);
	if (i2c_init(0, PAD_I2C_SDA, PAD_I2C_SCL, PAD_FUNC_BUS, BUS_HZ))
		log_printf("i2c: failed\n");
	light_ready = light_ltr308.init();
	motion_init();
	for (;;) {
		pass_irqs = irq_get_count();
		wdt_feed();
		receive();
		uint32_t now = time_ms();
		poll_crown();
		poll_light(now);
		motion_poll(now);
		send_log();
		spis_poll();
		if (can_sleep_deep())
			spis_step_suspend(now);
		else
			spis_wake();
		timer_sleep(choose_sleep_ms(), choose_sleep_depth(), has_work);
	}
}
