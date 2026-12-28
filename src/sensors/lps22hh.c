/* The LPS22HH stays in power-down and takes one conversion per start,
 * in its low-current mode. The bus and the address are those of the
 * chips put to sleep at boot, which also clears its one-shot. */
#include "asteroid.h"
#include "board/board.h"
#include "sensors/lps22hh.h"

#define BUS  (board->chips_off.i2c.bus)
#define ADDR 0x5c

#define WHO_AM_I     0x0f
#define CTRL_REG1    0x10
#define CTRL_REG2    0x11
#define STATUS       0x27
#define PRESS_OUT_XL 0x28
#define ID           0xb3
#define BDU          0x02
#define IF_ADD_INC   0x10
#define ONE_SHOT     0x01
#define P_DA         0x01

static bool checked, present, started;
static uint32_t reads, errors, misses;
static int32_t last;

static int wr(uint8_t reg, uint8_t v)
{
	int ret = i2c_reg_write(BUS, ADDR, reg, v);
	errors += ret != 0;
	return ret;
}

static bool probe(void)
{
	const struct board_i2c *b = &board->chips_off.i2c;
	uint8_t chip_id = 0;
	int ret = i2c_init(b->bus, b->sda, b->scl, b->func, 400000);
	if (!ret)
		ret = i2c_reg_read(BUS, ADDR, WHO_AM_I, &chip_id, 1);
	if (!ret && chip_id == ID)
		ret = wr(CTRL_REG1, BDU);
	if (!ret && chip_id == ID)
		ret = wr(CTRL_REG2, IF_ADD_INC);
	/* A reading left from before the reset reads as done at once. */
	if (!ret && chip_id == ID) {
		uint8_t old[3];
		ret = i2c_reg_read(BUS, ADDR, PRESS_OUT_XL, old, sizeof old);
	}
	if (ret) {
		if (!misses++)
			log_printf("barometer: no answer (%d)\n", ret);
		return false;
	}
	checked = true;
	present = chip_id == ID;
	log_printf("barometer: %s (id %02x)\n", present ? "LPS22HH" : "no LPS22HH", chip_id);
	return present;
}

bool lps22hh_start(void)
{
	if (!checked && !probe())
		return false;
	if (!present || wr(CTRL_REG2, IF_ADD_INC | ONE_SHOT))
		return false;
	started = true;
	return true;
}

bool lps22hh_read(int32_t *pressure)
{
	uint8_t status = 0, bytes[3];
	if (!started)
		return false;
	if (i2c_reg_read(BUS, ADDR, STATUS, &status, 1)) {
		errors++;
		return false;
	}
	if (!(status & P_DA))
		return false;
	if (i2c_reg_read(BUS, ADDR, PRESS_OUT_XL, bytes, sizeof bytes)) {
		errors++;
		return false;
	}
	started = false;
	reads++;
	last = (int32_t)((uint32_t)bytes[0] << 8 | (uint32_t)bytes[1] << 16 |
			 (uint32_t)bytes[2] << 24) >>
	       8;
	*pressure = last;
	return true;
}

void lps22hh_lost(void)
{
	checked = started = false;
}

void lps22hh_status(say_fn say)
{
	if (checked || misses)
		say("barometer: %s, %lu reads, last %ld.%02ld hPa, %lu errors, %lu unanswered\n",
		    !checked ? "not answering" :
		    present  ? "LPS22HH" :
			       "absent",
		    reads, (long)(last / LPS22HH_PER_HPA),
		    (long)(last % LPS22HH_PER_HPA * 100 / LPS22HH_PER_HPA), errors, misses);
}
