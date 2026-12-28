/* tetra's light sensor, a ROHM BH1721FVC. It takes commands of a single
 * byte and is read without a register address: a 16-bit count, high byte
 * first, from its continuous auto resolution mode. The lux are those of
 * the vendor's sensor HAL, which allows for the cover glass. A reading
 * needs one conversion since the sensor was switched on; kept on between
 * readings it has the latest one at any time. */
#include "asteroid.h"
#include "board/board.h"

#define BUS        (board->light_pins.i2c.bus)
#define ADDR       (board->light_pins.i2c.addr)
#define GPIO_RESET (board->light_pins.reset_gpio) /* low holds it in reset */
#define BUS_HZ     400000

#define CMD_POWER_DOWN 0x00
#define CMD_POWER_ON   0x01
#define CMD_AUTO       0x10

#define RESET_MS 2
/* The data sheet's longest auto resolution conversion (180 + 24 ms). */
#define CONVERSION_MS 210
#define DARK_COUNTS   2
#define LUX_PER_COUNT 12
#define LUX_MAX       10240

static bool ready, running, kept;
static uint32_t enabled_t;
static uint16_t last_raw;
static int32_t last_lux = -1;

static int command(uint8_t cmd)
{
	return i2c_xfer(BUS, ADDR, &cmd, 1, NULL, 0);
}

static int enable(void)
{
	int ret = command(CMD_POWER_ON);
	if (!ret)
		ret = command(CMD_AUTO);
	enabled_t = time_ms();
	return ret;
}

static void disable(void)
{
	command(CMD_POWER_DOWN);
}

static bool bh1721_init(void)
{
	if (GPIO_RESET) {
		gpio_set(GPIO_RESET, 1);
		gpio_config(GPIO_RESET, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		gpio_set(GPIO_RESET, 1);
		delay_ms(RESET_MS);
	}
	int ret = i2c_init(BUS, board->light_pins.i2c.sda, board->light_pins.i2c.scl,
			   board->light_pins.i2c.func, BUS_HZ);
	if (!ret)
		ret = command(CMD_POWER_ON);
	if (!ret)
		ret = command(CMD_POWER_DOWN);
	if (ret) {
		log_printf("light: bh1721 not found (%d)\n", ret);
		return false;
	}
	ready = true;
	log_printf("light: bh1721\n");
	return true;
}

static void bh1721_start(void)
{
	if (!ready || kept)
		return;
	running = !enable();
	if (!running)
		disable();
}

/* Kept on, it does not wait for the first conversion, which would stall
 * the frames: there is no reading yet. */
static int32_t bh1721_finish(void)
{
	if (!ready || (!running && !kept))
		return -1;
	uint32_t gone = time_ms() - enabled_t;
	if (gone < CONVERSION_MS) {
		if (kept)
			return -1;
		delay_ms(CONVERSION_MS - gone);
	}
	uint8_t b[2];
	int ret = i2c_xfer(BUS, ADDR, NULL, 0, b, sizeof b);
	running = false;
	if (!kept)
		disable();
	if (ret)
		return -1;
	last_raw = (uint16_t)(b[0] << 8 | b[1]);
	last_lux = last_raw > DARK_COUNTS ? (last_raw - DARK_COUNTS) * LUX_PER_COUNT : 0;
	if (last_lux > LUX_MAX)
		last_lux = LUX_MAX;
	return last_lux;
}

static void bh1721_keep(bool on)
{
	if (!ready || on == kept)
		return;
	running = false;
	kept = on && !enable();
	if (!kept)
		disable();
}

static void bh1721_command(const char *args, say_fn say)
{
	say("light: bh1721 raw %u, lux %ld, kept %u\n", last_raw, (long)last_lux, kept);
}

const struct light_driver light_bh1721 = {
	.init = bh1721_init,
	.start = bh1721_start,
	.finish = bh1721_finish,
	.keep = bh1721_keep,
	.command = bh1721_command,
};
