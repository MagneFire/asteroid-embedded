/* swift's light sensor, a Dyna Image AL3320B at 0x1c on its own I2C bus,
 * which the modem's sensor firmware drives under stock. Its rail is
 * always on. The chip converts continuously while enabled, so a reading
 * is the 16-bit count after at least one conversion since enabling it,
 * times the lux per count of its range. The interrupt line is not used.
 *
 * Two of its four ranges are used: 0.032 lux per count up to about
 * 2000 lux and 0.512 above. A count near the top of the fine range, or
 * near the bottom of the coarse one, gives no reading and switches; with
 * the chip kept on between readings the next one is in the new range,
 * otherwise it is read again at once. */
#include "asteroid.h"
#include "board/board.h"

#define BUS    (board->light_pins.i2c.bus)
#define ADDR   (board->light_pins.i2c.addr)
#define BUS_HZ 100000

#define REG_CONFIG    0x00
#define REG_WAIT      0x06
#define REG_RANGE     0x07
#define REG_MEAN_TIME 0x09
#define REG_DATA      0x22

#define CONFIG_ENABLE 0x01
#define MEAN_TIME     4
#define RANGE_COARSE  0
#define RANGE_FINE    2
#define RANGE_SHIFT   1

/* Lux per count, in thousandths. */
#define COARSE_MLUX   512
#define FINE_MLUX     32
#define FINE_TOP      60000
#define COARSE_BOTTOM 3000

#define CONVERSION_MS 100

static bool ready, running, kept, fresh, fine = true;
static uint32_t enabled_t;

static int enable(void)
{
	int ret = i2c_reg_write(BUS, ADDR, REG_RANGE,
				(fine ? RANGE_FINE : RANGE_COARSE) << RANGE_SHIFT);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_CONFIG, CONFIG_ENABLE);
	enabled_t = time_ms();
	fresh = true;
	return ret;
}

static void disable(void)
{
	i2c_reg_write(BUS, ADDR, REG_CONFIG, 0);
}

/* -1 with no reading, after switching the range if the count asks for it. */
static int32_t measure(void)
{
	uint32_t gone = time_ms() - enabled_t;
	if (gone < CONVERSION_MS)
		delay_ms(CONVERSION_MS - gone);
	uint8_t b[2];
	if (i2c_reg_read(BUS, ADDR, REG_DATA, b, 2))
		return -1;
	uint32_t count = (uint32_t)(b[0] | b[1] << 8);
	/* The conversion time at this mean time is not known, and the data
	 * reads 0 until the first one is done: a 0 straight after enabling
	 * counts only once the next read agrees. In the coarse range a 0
	 * switches to the fine one either way. */
	bool first = fresh;
	fresh = false;
	if (first && !count && fine) {
		enabled_t = time_ms();
		return -1;
	}
	if (fine ? count >= FINE_TOP : count < COARSE_BOTTOM) {
		fine = !fine;
		if (i2c_reg_write(BUS, ADDR, REG_RANGE,
				  (fine ? RANGE_FINE : RANGE_COARSE) << RANGE_SHIFT))
			return -1;
		enabled_t = time_ms();
		fresh = true;
		return -1;
	}
	return (int32_t)(count * (fine ? FINE_MLUX : COARSE_MLUX) / 1000);
}

static bool al3320_init(void)
{
	int ret = i2c_init(BUS, board->light_pins.i2c.sda, board->light_pins.i2c.scl,
			   board->light_pins.i2c.func, BUS_HZ);
	uint8_t config = 0xff;
	if (!ret)
		ret = i2c_reg_read(BUS, ADDR, REG_CONFIG, &config, 1);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_MEAN_TIME, MEAN_TIME);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_WAIT, 0);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_CONFIG, 0);
	if (ret) {
		log_printf("light: al3320 not found (%d)\n", ret);
		return false;
	}
	ready = true;
	log_printf("light: al3320, config was %02x\n", config);
	return true;
}

static void al3320_start(void)
{
	if (!ready)
		return;
	running = kept || !enable();
	if (!running && !kept)
		disable();
}

static int32_t al3320_finish(void)
{
	if (!running)
		return -1;
	running = false;
	int32_t lux = measure();
	for (int i = 0; lux < 0 && !kept && i < 2; i++)
		lux = measure();
	if (!kept)
		disable();
	return lux;
}

static void al3320_keep(bool on)
{
	if (!ready || on == kept)
		return;
	running = false;
	kept = on && !enable();
	if (!kept)
		disable();
}

const struct light_driver light_al3320 = {
	.init = al3320_init,
	.start = al3320_start,
	.finish = al3320_finish,
	.keep = al3320_keep,
};
