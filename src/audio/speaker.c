/* The speaker amplifier: an NXP TFA9895 at 0x34 on BLSP1 QUP3 (gpio
 * 10 and 11), the address and type in the vendor's tuning container.
 * Its registers are 16 bits, big-endian; register 3 holds the
 * revision, 0x12 for the TFA9895. */
#include "asteroid.h"
#include "board/board.h"
#include "speaker.h"

#define BUS     (board->speaker.bus)
#define ADDR    (board->speaker.addr)
#define REG_REV 0x03

static int read_reg(uint8_t reg, uint16_t *val)
{
	uint8_t b[2];
	int ret = i2c_reg_read(BUS, ADDR, reg, b, 2);
	if (!ret)
		*val = (uint16_t)(b[0] << 8 | b[1]);
	return ret;
}

int speaker_probe(uint16_t *rev)
{
	static bool bus;
	int ret;
	if (!ADDR)
		return -ENODEV;
	if (!bus && (ret = i2c_init(BUS, board->speaker.sda, board->speaker.scl,
				    board->speaker.func, 384000)))
		return ret;
	bus = true;
	return read_reg(REG_REV, rev);
}
