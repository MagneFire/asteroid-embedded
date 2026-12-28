#include "asteroid.h"
#include "board/board.h"
#include "storage/firmware.h"
#include "sensors/ltr308.h"

#define BUS    (board->light_pins.i2c.bus)
#define ADDR   (board->light_pins.i2c.addr)
#define CAL    (board->light_pins)
#define BUS_HZ 400000

#define REG_MAIN_CTRL     0x00
#define REG_ALS_MEAS_RATE 0x04
#define REG_ALS_GAIN      0x05
#define REG_PART_ID       0x06
#define REG_MAIN_STATUS   0x07
#define REG_ALS_DATA_0    0x0d

#define MAIN_CTRL_ON       0x03 /* bit 0 too, like the vendor */
#define MAIN_CTRL_SW_RESET 0x10
#define STATUS_ALS_DATA    0x08
#define PART_ID            0xb1
#define PART_ID_MASK       0xf0
#define MEAS_RATE          (LTR308_RES_19BIT << 4 | 2)

#define RESET_MS      10
#define CONVERSION_MS 210
#define TIMEOUT_MS    300

static bool ready, running, kept, have_sample;
static uint32_t enabled_t, last_raw;
static int32_t last_lux = -1;
static uint16_t cal_factor;

static int enable(void)
{
	int ret = i2c_reg_write(BUS, ADDR, REG_MAIN_CTRL, MAIN_CTRL_ON);
	if (!ret) {
		have_sample = false;
		enabled_t = time_ms();
	}
	return ret;
}

static void disable(void)
{
	have_sample = false;
	i2c_reg_write(BUS, ADDR, REG_MAIN_CTRL, 0);
}

/* Kept on, it does not wait for a conversion, which would stall the frames. */
static int32_t measure(void)
{
	uint32_t gone = time_ms() - enabled_t;
	if (!have_sample && gone < CONVERSION_MS) {
		if (kept)
			return -1;
		delay_ms(CONVERSION_MS - gone);
	}
	uint8_t status = 0, b[3];
	for (;;) {
		if (i2c_reg_read(BUS, ADDR, REG_MAIN_STATUS, &status, 1))
			return -1;
		/* Kept on, the data status clears with each read but the data stays valid. */
		if ((kept && have_sample) || (status & STATUS_ALS_DATA))
			break;
		if (kept || time_ms() - enabled_t > TIMEOUT_MS)
			return -1;
		delay_ms(1);
	}
	if (i2c_reg_read(BUS, ADDR, REG_ALS_DATA_0, b, sizeof b))
		return -1;
	have_sample = true;
	last_raw = ltr308_count(b);
	last_lux = ltr308_calc_lux(last_raw, cal_factor);
	return last_lux;
}

static void read_k(void)
{
	uint8_t b[LTR308_CAL_LEN];
	int n = CAL.cal_part ?
			firmware_read_from(CAL.cal_part, CAL.cal_path, CAL.cal_off, b, sizeof b) :
			-ENODEV;
	cal_factor = n == (int)sizeof b ? ltr308_cal_k(b) : 0;
	if (cal_factor) {
		log_printf("light: ltr308 K %u from %s%s\n", cal_factor, CAL.cal_part,
			   CAL.cal_path);
		return;
	}
	cal_factor = CAL.cal_default;
	if (CAL.cal_part)
		log_printf("light: ltr308 no calibration in %s%s (%d), K %u\n", CAL.cal_part,
			   CAL.cal_path, n, cal_factor);
}

static bool ltr308_init(void)
{
	uint8_t id = 0;
	int ret = i2c_init(BUS, board->light_pins.i2c.sda, board->light_pins.i2c.scl,
			   board->light_pins.i2c.func, BUS_HZ);
	if (!ret)
		ret = i2c_reg_read(BUS, ADDR, REG_PART_ID, &id, 1);
	if (!ret && (id & PART_ID_MASK) != (PART_ID & PART_ID_MASK))
		ret = -ENODEV;
	if (!ret) {
		/* The reset bit does not answer the write. */
		i2c_reg_write(BUS, ADDR, REG_MAIN_CTRL, MAIN_CTRL_SW_RESET);
		delay_ms(RESET_MS);
		ret = i2c_reg_write(BUS, ADDR, REG_ALS_MEAS_RATE, MEAS_RATE);
	}
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_ALS_GAIN, LTR308_GAIN_18X);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_MAIN_CTRL, 0);
	if (ret) {
		log_printf("light: ltr308 not found (%d, id %02x)\n", ret, id);
		return false;
	}
	ready = true;
	log_printf("light: ltr308, id %02x\n", id);
	read_k();
	return true;
}

static void ltr308_start(void)
{
	if (!ready)
		return;
	running = kept || !enable();
	if (!running && !kept)
		disable();
}

static int32_t ltr308_finish(void)
{
	if (!running && !kept)
		return -1;
	running = false;
	int32_t lux = measure();
	if (!kept)
		disable();
	return lux;
}

static void ltr308_keep(bool on)
{
	if (!ready || on == kept)
		return;
	running = false;
	kept = on && !enable();
	if (!kept)
		disable();
}

static void ltr308_command(const char *args, say_fn say)
{
	say("light: ltr308 raw %lu, K %u, lux %ld, kept %u\n", last_raw, cal_factor, (long)last_lux,
	    kept);
}

const struct light_driver light_ltr308 = {
	.init = ltr308_init,
	.start = ltr308_start,
	.finish = ltr308_finish,
	.keep = ltr308_keep,
	.command = ltr308_command,
};
