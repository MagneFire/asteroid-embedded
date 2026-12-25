/* DRV2605 haptic driver, enabled by a gpio, with these ERM motor
 * settings: closed loop, library D, the board's rated voltage and
 * overdrive clamp (sturgeon's: rated 0x7e, clamp 0xa0 during the
 * auto-calibration at init and 0x96 afterwards), signed real-time
 * playback. The motor runs in real-time playback mode and stands by when
 * off. A board without a trigger line gives trigger 0. */
#include "asteroid.h"
#include "storage/storage.h"

#define BUS            (board->motor_pins.i2c.bus)
#define ADDR           (board->motor_pins.i2c.addr)
#define RATED          (board->motor_pins.rated ? board->motor_pins.rated : 0x7e)
#define CLAMP_CAL      (board->motor_pins.clamp ? board->motor_pins.clamp : 0xa0)
#define CLAMP_RUN      (board->motor_pins.clamp ? board->motor_pins.clamp : 0x96)
#define GPIO_TRIGGER   (board->motor_pins.trigger)
#define GPIO_ENABLE    (board->motor_pins.enable)
#define KV_CALIBRATION "haptics.cal"

#define REG_STATUS   0x00
#define REG_MODE     0x01
#define REG_RTP      0x02
#define REG_LIBRARY  0x03
#define REG_GO       0x0c
#define REG_RATED    0x16
#define REG_CLAMP    0x17
#define REG_CAL_COMP 0x18
#define REG_CAL_BEMF 0x19
#define REG_FEEDBACK 0x1a
#define REG_CONTROL2 0x1c
#define REG_CONTROL3 0x1d

#define MODE_INTERNAL     0x00
#define MODE_RTP          0x05
#define MODE_CALIBRATE    0x07
#define MODE_STANDBY      0x40
#define FEEDBACK_LRA      0x80
#define CONTROL2_BIDIR    0x80
#define CONTROL3_ERM_OPEN 0x20
#define CONTROL3_LRA_OPEN 0x01
#define CONTROL3_UNSIGNED 0x08
#define STATUS_DIAG       0x08

static int write_reg(uint8_t reg, uint8_t val)
{
	uint8_t b[2] = { reg, val };
	return i2c_xfer(BUS, ADDR, b, 2, NULL, 0);
}

static int read_reg(uint8_t reg, uint8_t *val)
{
	return i2c_xfer(BUS, ADDR, &reg, 1, val, 1);
}

static int update_reg(uint8_t reg, uint8_t mask, uint8_t val)
{
	uint8_t v;
	int ret = read_reg(reg, &v);
	return ret ? ret : write_reg(reg, (uint8_t)((v & ~mask) | val));
}

static int calibrate(uint8_t *status)
{
	int ret;
	if ((ret = write_reg(REG_MODE, MODE_CALIBRATE)) || (ret = write_reg(REG_GO, 1)))
		return ret;
	uint32_t t0 = time_ms();
	uint8_t go = 1;
	while (go & 1) {
		if (time_ms() - t0 > 2000)
			return -10;
		delay_ms(10);
		wdt_feed();
		if ((ret = read_reg(REG_GO, &go)))
			return ret;
	}
	return read_reg(REG_STATUS, status);
}

static bool drv2605_init(void)
{
	if (GPIO_TRIGGER) {
		gpio_config(GPIO_TRIGGER, 0, GPIO_OUTPUT, GPIO_PULL_DOWN, 2);
		gpio_set(GPIO_TRIGGER, 0);
	}
	gpio_config(GPIO_ENABLE, 0, GPIO_OUTPUT, GPIO_PULL_DOWN, 2);
	gpio_set(GPIO_ENABLE, 1);
	delay_ms(10);
	if (i2c_init(BUS, board->motor_pins.i2c.sda, board->motor_pins.i2c.scl,
		     board->motor_pins.i2c.func, 384000))
		return false;
	uint8_t status, feedback, bemf;
	int ret;
	if ((ret = read_reg(REG_STATUS, &status))) {
		log_printf("haptics: no answer (%d)\n", ret);
		return false;
	}
	if ((ret = write_reg(REG_MODE, MODE_INTERNAL)))
		return false;
	if (!read_reg(REG_FEEDBACK, &feedback) && !read_reg(REG_CAL_BEMF, &bemf) &&
	    ((feedback & FEEDBACK_LRA) || bemf == 0xff)) {
		write_reg(REG_FEEDBACK, 0x36);
		write_reg(REG_CAL_BEMF, 0x6d);
	}
	if ((ret = write_reg(REG_LIBRARY, 0x04)) || (ret = write_reg(REG_RATED, RATED)) ||
	    (ret = write_reg(REG_CLAMP, CLAMP_CAL)) ||
	    (ret = update_reg(REG_FEEDBACK, FEEDBACK_LRA, 0)) ||
	    (ret = update_reg(REG_CONTROL2, CONTROL2_BIDIR, CONTROL2_BIDIR)) ||
	    (ret = update_reg(REG_CONTROL3,
			      CONTROL3_ERM_OPEN | CONTROL3_LRA_OPEN | CONTROL3_UNSIGNED, 0)) ||
	    (ret = write_reg(REG_RTP, 0x7f))) {
		log_printf("haptics: setup failed (%d)\n", ret);
		return false;
	}
	uint8_t saved[3] = { 0 }, cal = 0;
	bool restored = kv_get(KV_CALIBRATION, saved, sizeof saved) == sizeof saved;
	if (restored) {
		ret = write_reg(REG_CAL_COMP, saved[0]);
		if (!ret)
			ret = write_reg(REG_CAL_BEMF, saved[1]);
		if (!ret)
			ret = write_reg(REG_FEEDBACK, saved[2]);
	} else {
		ret = calibrate(&cal);
		if (!ret && !(cal & STATUS_DIAG) && !read_reg(REG_CAL_COMP, &saved[0]) &&
		    !read_reg(REG_CAL_BEMF, &saved[1]) && !read_reg(REG_FEEDBACK, &saved[2]))
			kv_set(KV_CALIBRATION, saved, sizeof saved);
	}
	write_reg(REG_MODE, MODE_STANDBY);
	write_reg(REG_CLAMP, CLAMP_RUN);
	log_printf(
		"haptics: drv2605 status %02x, %s %d, status %02x comp %02x bemf %02x feedback %02x\n",
		status, restored ? "restored calibration" : "calibration", ret, cal, saved[0],
		saved[1], saved[2]);
	return !ret && !(cal & STATUS_DIAG);
}

static void drv2605_set(bool on)
{
	write_reg(REG_MODE, on ? MODE_RTP : MODE_STANDBY);
}

const struct motor_driver motor_drv2605 = { .init = drv2605_init, .set = drv2605_set };
