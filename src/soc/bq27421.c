#include <errno.h>
#include "bq27421.h"

static int word(const struct bq27421_io *io, uint8_t reg, uint16_t *v)
{
	uint8_t b[2];
	int ret = io->read(reg, b, 2);
	if (!ret)
		*v = (uint16_t)(b[0] | b[1] << 8);
	return ret;
}

/* A Control subcommand's answer. */
static int bq27421_control(const struct bq27421_io *bus_io, uint16_t sub, uint16_t *out)
{
	uint8_t b[2] = { (uint8_t)sub, (uint8_t)(sub >> 8) };
	int ret = bus_io->write(BQ27421_CONTROL, b, 2);
	return ret ? ret : word(bus_io, BQ27421_CONTROL, out);
}

int bq27421_probe(const struct bq27421_io *io, uint16_t *type, uint16_t *status)
{
	int ret = bq27421_control(io, BQ27421_DEVICE_TYPE, type);
	if (!ret)
		ret = bq27421_control(io, 0x0000, status);
	if (ret)
		return ret;
	return *type == BQ27421_TYPE ? 0 : -ENODEV;
}

int bq27421_read(const struct bq27421_io *io, struct bq27421_reading *r)
{
	uint16_t t, mv, flags, cur, soc;
	int e;
	if ((e = word(io, BQ27421_TEMP, &t)) || (e = word(io, BQ27421_VOLTAGE, &mv)) ||
	    (e = word(io, BQ27421_FLAGS, &flags)) || (e = word(io, BQ27421_AVG_CURRENT, &cur)) ||
	    (e = word(io, BQ27421_SOC, &soc)))
		return e;
	/* Temperature in 0.1 K. */
	*r = (struct bq27421_reading){ mv, flags, (uint8_t)(soc > 100 ? 100 : soc), (int16_t)cur,
				       (int16_t)(t - 2732) };
	return 0;
}

static int sub(const struct bq27421_io *io, uint16_t cmd)
{
	uint8_t b[2] = { (uint8_t)cmd, (uint8_t)(cmd >> 8) };
	return io->write(BQ27421_CONTROL, b, 2);
}

static int byte_wr(const struct bq27421_io *io, uint8_t reg, uint8_t v)
{
	return io->write(reg, &v, 1);
}

int bq27421_seal(const struct bq27421_io *io)
{
	return sub(io, BQ27421_SEALED);
}

#define ENTER_TRIES    10
#define EXIT_TRIES     100
#define CFG_WAIT_MS    100
#define UNSEAL_WAIT_MS 100
#define BLOCK_WAIT_MS  10

static int cfgupdate(const struct bq27421_io *io, bool on)
{
	for (unsigned i = 0;; i++) {
		uint16_t flags;
		int ret = word(io, BQ27421_FLAGS, &flags);
		if (ret)
			return ret;
		if (!!(flags & BQ27421_FLAG_CFGUPMODE) == on)
			return 0;
		if (i == (on ? ENTER_TRIES : EXIT_TRIES))
			return -ETIMEDOUT;
		if ((ret = sub(io, on ? BQ27421_SET_CFGUPDATE : BQ27421_EXIT_CFGUPDATE)))
			return ret;
		io->wait_ms(CFG_WAIT_MS);
	}
}

/* One byte of a data memory block changed under mask, with the block's
 * checksum kept right. */
static int mem_byte(const struct bq27421_io *io, uint8_t cls, uint8_t off, uint8_t mask, uint8_t v)
{
	uint8_t sum, old;
	int ret;
	if ((ret = byte_wr(io, BQ27421_DATA_CLASS, cls)) ||
	    (ret = byte_wr(io, BQ27421_DATA_BLOCK, 0)))
		return ret;
	io->wait_ms(BLOCK_WAIT_MS);
	if ((ret = io->read(BQ27421_BLOCK_SUM, &sum, 1)) ||
	    (ret = io->read((uint8_t)(BQ27421_BLOCK_DATA + off), &old, 1)))
		return ret;
	uint8_t now = (uint8_t)((old & ~mask) | (v & mask));
	if ((ret = byte_wr(io, (uint8_t)(BQ27421_BLOCK_DATA + off), now)))
		return ret;
	return byte_wr(io, BQ27421_BLOCK_SUM, (uint8_t)(sum + old - now));
}

int bq27421_power_off_data(const struct bq27421_io *io)
{
	uint16_t status;
	int ret;
	if ((ret = sub(io, BQ27421_UNSEAL_KEY)) || (ret = sub(io, BQ27421_UNSEAL_KEY)))
		return ret;
	io->wait_ms(UNSEAL_WAIT_MS);
	if ((ret = bq27421_control(io, 0x0000, &status)))
		return ret;
	if (status & BQ27421_STATUS_SS)
		return -EIO;
	if ((ret = cfgupdate(io, true)) || (ret = byte_wr(io, BQ27421_BLOCK_CTRL, 0)) ||
	    (ret = mem_byte(io, BQ27421_CLASS_REGISTERS, 0, 0x05, 0)) ||
	    (ret = mem_byte(io, BQ27421_CLASS_STATE, 2, 0x80, 0)))
		return ret;
	return cfgupdate(io, false);
}
