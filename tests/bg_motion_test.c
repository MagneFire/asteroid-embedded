/* The BG's motion sensor on a faked chip: its configuration in pieces, its
 * modes and axes, and the steps, tilts and field made of its samples. */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "soc/qcc1110/motion.c"
#include "check.h"

#define ONE_G 8192

struct bg_wants wants;

static uint32_t now;
static uint8_t regs[0x80], loaded[BG_IMU_CONFIG_LENGTH + 64];
static unsigned loaded_bytes, reads;
static bool irq_on, on_spi, refuses, broken_config;
static void (*irq_handler)(unsigned pad);
static uint32_t mag_period;
static int16_t mag_field[3];
static int mag_result;
static struct bg_steps last_steps;
static struct bg_accel last_accel;
static struct bg_mag last_mag;
static unsigned step_events, accel_events, tilt_events, mag_events;

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t duration_ms)
{
	now += duration_ms;
}

void delay_us(uint32_t duration_us)
{
}

void gpio_irq_config(unsigned gpio, unsigned type, void (*irq_fn)(unsigned gpio))
{
	CHECK(gpio == 23 && type == GPIO_IRQ_EDGE_RISING);
	irq_handler = irq_fn;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	irq_on = enabled;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	     uint8_t *read_buf, unsigned read_len)
{
	CHECK(addr == 0x0c && read_len == 1);
	read_buf[0] = 0x48;
	return 0;
}

static void write_chip(uint8_t reg, const uint8_t *data, unsigned length)
{
	if (reg == 0x5e) {
		unsigned offset = 2 * (regs[0x5b] + 16u * regs[0x5c]);
		CHECK(!regs[0x7c] && !regs[0x59] && offset + length <= sizeof loaded);
		memcpy(loaded + offset, data, length);
		loaded_bytes += length;
		return;
	}
	if (reg >= 0x40 && reg < 0x5b && reg != 0x59)
		CHECK(!(regs[0x7c] & 1));
	memcpy(regs + reg, data, length);
	if (reg == 0x59 && data[0] == 1 && !broken_config)
		regs[0x21] = loaded_bytes == BG_IMU_CONFIG_LENGTH;
}

int spi_write_read(const uint8_t *write_buf, unsigned write_len, uint8_t *read_buf,
		   unsigned read_len)
{
	if (refuses)
		return -EIO;
	if (!read_len) {
		CHECK(on_spi && !(write_buf[0] & 0x80));
		write_chip(write_buf[0], write_buf + 1, write_len - 1);
		return 0;
	}
	CHECK(write_len == 1 && (write_buf[0] & 0x80));
	reads++;
	/* A byte of nothing first, and the first read only wakes it. */
	memset(read_buf, 0xee, read_len);
	if (on_spi)
		memcpy(read_buf + 1, regs + (write_buf[0] & 0x7f), read_len - 1);
	on_spi = true;
	return 0;
}

bool ak09918_set_period(uint32_t period_ms)
{
	mag_period = period_ms;
	return true;
}

int ak09918_read(int16_t field[3])
{
	memcpy(field, mag_field, sizeof mag_field);
	return mag_result;
}

int bg_send_event(enum bg_type type, const void *payload, uint16_t length)
{
	switch (type) {
	case BG_STEPS:
		memcpy(&last_steps, payload, length);
		step_events++;
		break;
	case BG_ACCEL:
		memcpy(&last_accel, payload, length);
		accel_events++;
		break;
	case BG_WRIST_TILT:
		tilt_events++;
		break;
	default:
		CHECK(type == BG_MAG && length == sizeof last_mag);
		memcpy(&last_mag, payload, length);
		mag_events++;
	}
	return 0;
}

/* A sample as the chip has it, from device axes. */
static void put_axes(uint8_t *out, float x, float y, float z_axis)
{
	const int16_t raw[3] = { (int16_t)(y * ONE_G), (int16_t)(-x * ONE_G),
				 (int16_t)(z_axis * ONE_G) };
	for (int i = 0; i < 3; i++) {
		out[2 * i] = (uint8_t)raw[i];
		out[2 * i + 1] = (uint8_t)((uint16_t)raw[i] >> 8);
	}
}

static void sample_after(uint32_t elapsed_ms, float x, float y, float z_axis)
{
	now += elapsed_ms;
	put_axes(regs + 0x0c, x, y, z_axis);
	regs[3] = 0x80;
	if (irq_on)
		irq_handler(23);
	motion_poll(now);
	regs[3] = 0;
}

static void test_config(void)
{
	uint8_t config[BG_IMU_CONFIG_LENGTH];
	for (unsigned i = 0; i < sizeof config; i++)
		config[i] = (uint8_t)(i * 5 + i / 256);
	regs[0] = 0x24;
	motion_init();
	CHECK(bmi26x_get_id() == 0x24 && !bmi26x_is_ready() && motion_has_compass());
	CHECK(bmi26x_set_mode(BMI26X_ACCEL) == -ENODEV && !bmi26x_set_mode(BMI26X_OFF));
	CHECK(bmi26x_load_config(64, config, 64) == -EINVAL);
	for (unsigned round = 0; round < 2; round++) {
		int ret = 0;
		broken_config = !round;
		loaded_bytes = 0;
		for (unsigned offset = 0; offset < sizeof config && !ret; offset += 64)
			ret = bmi26x_load_config(
				offset, config + offset,
				sizeof config - offset < 64 ? sizeof config - offset : 64);
		CHECK(ret == (round ? 0 : -ETIMEDOUT) && bmi26x_is_ready() == round);
	}
	CHECK(!memcmp(loaded, config, sizeof config));
	CHECK(regs[0x41] == 1 && regs[0x53] == 0x0a && regs[0x54] == 0x0a && regs[0x58] == 0x44);
	CHECK(!regs[0x7d] && regs[0x7c] == 1 && !irq_on);
	/* It keeps it over a restart of ours. */
	CHECK(!bmi26x_init() && bmi26x_is_ready());
}

static void test_accel(void)
{
	wants.enabled[BG_SENSOR_ACCEL] = true;
	wants.period_ms[BG_SENSOR_ACCEL] = 100;
	motion_update();
	CHECK(regs[0x7d] == 4 && regs[0x40] == 0x26 && irq_on);
	sample_after(100, 0.25f, -0.5f, 1);
	CHECK(accel_events == 1 && last_accel.accel_mg[0] == 250 &&
	      last_accel.accel_mg[1] == -500 && last_accel.accel_mg[2] == 1000);
	sample_after(40, 0, 0, 1);
	sample_after(40, 0, 0, 1);
	CHECK(accel_events == 1);
	sample_after(40, 0, 0, 1);
	CHECK(accel_events == 2);
	/* An interrupt that does not come is not waited for. */
	irq_on = false;
	reads = 0;
	now += 30;
	motion_poll(now);
	CHECK(!reads);
	sample_after(30, 0, 1, 0);
	CHECK(reads == 2);
	wants.enabled[BG_SENSOR_ACCEL] = false;
	motion_update();
	CHECK(!regs[0x7d]);
	reads = 0;
	motion_poll(now += 1000);
	CHECK(!reads);
}

static void walk(unsigned seconds)
{
	for (unsigned i = 0; i < seconds * 25; i++)
		sample_after(40, 0, 0, 1 + 0.3f * sinf((float)i * 0.04f * 2 * 3.14159f * 1.8f));
}

static void test_steps(void)
{
	wants.enabled[BG_SENSOR_STEPS] = true;
	motion_update();
	step_events = 0;
	walk(20);
	CHECKF(last_steps.steps >= 33 && last_steps.steps <= 37 && last_steps.walking, "%u steps",
	       last_steps.steps);
	CHECK(step_events >= 15 && step_events <= 20);
	/* Asleep the AP is woken once a minute at most, and told all at the
	 * end. */
	wants.asleep = true;
	motion_update();
	step_events = 0;
	walk(50);
	CHECK(step_events <= 1);
	wants.asleep = false;
	motion_update();
	uint32_t before = last_steps.steps;
	sample_after(1000, 0, 0, 1);
	CHECK(last_steps.steps > before);
}

static void hold(unsigned samples, float y, float z_axis)
{
	for (unsigned i = 0; i < samples; i++)
		sample_after(40, 0, y, z_axis);
}

/* The arm hangs, and then comes up to look at the watch. */
static void raise_arm(void)
{
	hold(60, -1, 0);
	for (unsigned i = 0; i <= 12; i++) {
		float angle = -1.5708f + 2.1f * (float)i / 12;
		sample_after(40, 0, sinf(angle), cosf(angle));
	}
	hold(30, sinf(0.53f), cosf(0.53f));
}

static void test_tilt(void)
{
	wants.enabled[BG_SENSOR_TILT] = true;
	wants.asleep = true;
	motion_update();
	raise_arm();
	CHECKF(tilt_events == 1, "%u tilts", tilt_events);
	wants.asleep = false;
	motion_update();
	raise_arm();
	CHECK(tilt_events == 1);
	wants.enabled[BG_SENSOR_TILT] = false;
	motion_update();
}

static void test_compass(void)
{
	wants.enabled[BG_SENSOR_MAG] = true;
	wants.period_ms[BG_SENSOR_MAG] = 20;
	motion_update();
	CHECK(regs[0x7d] == 6 && regs[0x40] == 0xa7 && !regs[0x7c] && mag_period == 20);
	memcpy(mag_field, (int16_t[]){ 10, 20, -30 }, sizeof mag_field);
	put_axes(regs + 0x12, 0.01f, 0.02f, 0.03f);
	step_events = 0;
	uint32_t before = last_steps.steps;
	/* The pedometer still gets 25 samples a second. */
	for (unsigned i = 0; i < 20 * 50; i++)
		sample_after(20, 0, 0, 1 + 0.3f * sinf((float)i * 0.02f * 2 * 3.14159f * 1.8f));
	CHECK(mag_events == 1000 && last_mag.field[0] == 20 && last_mag.field[1] == -10 &&
	      last_mag.field[2] == -30 && last_mag.has_motion && !last_mag.overflow);
	CHECK(last_mag.gyro[0] == 81 && last_mag.gyro[1] == 163);
	CHECK(last_steps.steps - before >= 30 && last_steps.steps - before <= 38);
	mag_result = AK09918_OVERFLOW;
	sample_after(20, 0, 0, 1);
	CHECK(last_mag.overflow);
	mag_result = AK09918_NONE;
	mag_events = 0;
	sample_after(20, 0, 0, 1);
	CHECK(!mag_events);
	wants.enabled[BG_SENSOR_MAG] = false;
	motion_update();
	CHECK(!mag_period && regs[0x7d] == 4);
}

static void test_errors(void)
{
	uint8_t bytes[BG_RAW_READ_MAX + 1];
	CHECK(bmi26x_read_reg(0, bytes, sizeof bytes) == -EINVAL);
	CHECK(bmi26x_write_reg(0, bytes, 0) == -EINVAL);
	refuses = true;
	CHECK(bmi26x_init() == -EIO);
	refuses = false;
	regs[0] = 0x27;
	CHECK(bmi26x_init() == -ENODEV);
}

int main(void)
{
	test_config();
	test_accel();
	test_steps();
	test_tilt();
	test_compass();
	test_errors();
	printf("bg_motion_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
