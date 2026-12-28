/* S-Boot loads the model and leaves the reset flag set; set again later, the model is lost. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/max17048.h"

#define BUS         (board->gauge.i2c.bus)
#define ADDR        (board->gauge.i2c.addr)
#define CELL        (board->gauge.cell_17048)
#define BUS_HZ      400000
#define POLL_MS     30000
#define FAILS_STALE 3

static bool ready, have, charging_now;
static uint32_t soc_max, errors, fails, read_t;
static uint16_t version, status;
static int temp = 200;
static struct gauge_reading last;

static int rd16(uint8_t reg, uint16_t *v)
{
	uint8_t b[2];
	int ret = i2c_reg_read(BUS, ADDR, reg, b, 2);
	errors += ret != 0;
	if (!ret)
		*v = (uint16_t)(b[0] << 8 | b[1]);
	return ret;
}

static int wr16(uint8_t reg, uint16_t v)
{
	uint8_t b[3] = { reg, (uint8_t)(v >> 8), (uint8_t)v };
	int ret = i2c_xfer(BUS, ADDR, b, 3, NULL, 0);
	errors += ret != 0;
	return ret;
}

static void rcomp_set(bool say)
{
	uint16_t cfg;
	uint8_t rcomp = max17048_calc_rcomp(CELL, charging_now, temp / 10);
	if (rd16(MAX17048_CONFIG, &cfg) || cfg >> 8 == rcomp)
		return;
	if (!wr16(MAX17048_CONFIG, (uint16_t)(rcomp << 8 | (cfg & 0xff))) && say)
		log_printf("gauge: rcomp %u\n", rcomp);
}

static void reading(void)
{
	uint16_t vcell, soc, crate;
	read_t = time_ms();
	if (rd16(MAX17048_STATUS, &status) || rd16(MAX17048_VCELL, &vcell) ||
	    rd16(MAX17048_SOC, &soc) || rd16(MAX17048_CRATE, &crate)) {
		fails++;
		return;
	}
	uint32_t voltage_mv = max17048_calc_mv(vcell);
	if (!max17048_is_sane(version, status, voltage_mv)) {
		if (!fails)
			log_printf("gauge: not believed, status %04x %lu mV\n", status, voltage_mv);
		fails = FAILS_STALE;
		return;
	}
	fails = 0;
	uint32_t soc01 = max17048_calc_soc01(soc);
	last = (struct gauge_reading){ voltage_mv, max17048_calc_percent(CELL, soc01, soc_max),
				       max17048_calc_crate_ua(crate, board->charger.cell_mah), temp,
				       read_t };
	have = true;
}

static bool max17048_init(void)
{
	if (!CELL || i2c_init(BUS, board->gauge.i2c.sda, board->gauge.i2c.scl,
			      board->gauge.i2c.func, BUS_HZ))
		return false;
	uint16_t vcell = 0, soc = 0, cfg = 0, mode = 0;
	if (rd16(MAX17048_VERSION, &version) || rd16(MAX17048_STATUS, &status) ||
	    rd16(MAX17048_VCELL, &vcell) || rd16(MAX17048_SOC, &soc) ||
	    rd16(MAX17048_CONFIG, &cfg) || rd16(MAX17048_MODE, &mode)) {
		log_printf("gauge: no MAX17048 (%lu errors)\n", errors);
		return false;
	}
	if ((status & MAX17048_STATUS_RI) &&
	    max17048_is_sane(version, status & ~MAX17048_STATUS_RI, max17048_calc_mv(vcell))) {
		uint16_t was = status;
		if (!wr16(MAX17048_STATUS, status & ~MAX17048_STATUS_RI))
			rd16(MAX17048_STATUS, &status);
		log_printf("gauge: reset flag cleared, status %04x -> %04x\n", was, status);
	}
	uint32_t soc01 = max17048_calc_soc01(soc);
	soc_max = soc01 > CELL->soc_max ? max17048_calc_full_max(CELL, soc01) : CELL->soc_max;
	log_printf("gauge: MAX17048 version %04x status %04x config %04x mode %04x, %lu mV, "
		   "%lu.%lu %%, full at %lu\n",
		   version, status, cfg, mode, max17048_calc_mv(vcell), soc01 / 10, soc01 % 10,
		   soc_max);
	ready = true;
	rcomp_set(true);
	reading();
	return true;
}

static void max17048_poll(bool now)
{
	if (ready && (now || !have || time_ms() - read_t >= POLL_MS))
		reading();
}

static bool max17048_read(struct gauge_reading *g)
{
	if (!have || fails >= FAILS_STALE)
		return false;
	*g = last;
	return true;
}

static void max17048_set_full(void)
{
	uint16_t soc;
	if (!ready || rd16(MAX17048_SOC, &soc))
		return;
	soc_max = max17048_calc_full_max(CELL, max17048_calc_soc01(soc));
	log_printf("gauge: full at %lu\n", soc_max);
	reading();
}

static void max17048_charging(bool on)
{
	if (!ready || on == charging_now)
		return;
	charging_now = on;
	rcomp_set(true);
}

static void max17048_host_temp(int decidegrees)
{
	temp = decidegrees;
	if (ready)
		rcomp_set(false);
}

const struct gauge_driver gauge_max17048 = {
	.init = max17048_init,
	.poll = max17048_poll,
	.read = max17048_read,
	.set_full = max17048_set_full,
	.charging = max17048_charging,
	.host_temp = max17048_host_temp,
};
