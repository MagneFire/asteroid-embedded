/* A bq27421 fuel gauge on I2C, only read: the bootloader writes the
 * cell's data into it. It counts on its own, so a reading is taken
 * whenever the charger asks and at most once a second. The gauge needs
 * a pause between commands. A gauge that did not answer is tried again
 * on the next ask, and after FAILS_STALE failed readings in a row the
 * last one is not given out. As the vendor does, 0 % at start with the
 * PMIC reading above 3.7 V is a fault of the gauge, shown as 50 % until
 * it gives more than 0 %; the gauge is sealed at start, and set up for
 * being off before the watch goes off. */
#include "asteroid.h"
#include "soc/bq27421.h"

#define BUS         (board->gauge.i2c.bus)
#define ADDR        (board->gauge.i2c.addr)
#define BUS_HZ      100000
#define GAP_US      100
#define MIN_READ_MS 1000
#define FAILS_STALE 3
#define FAULT_MV    3700
#define FAULT_SOC   50

static struct gauge_reading last;
static bool ready, have, faulty, checked;
static uint32_t read_t, errors, fails;
static uint16_t last_flags = 0xffff;

static int io_read(uint8_t reg, uint8_t *buf, unsigned n)
{
	delay_us(GAP_US);
	int ret = i2c_xfer(BUS, ADDR, &reg, 1, buf, n);
	if (ret)
		errors++;
	return ret;
}

static int io_write(uint8_t reg, const uint8_t *buf, unsigned n)
{
	uint8_t b[3] = { reg };
	if (n > 2)
		return -3;
	for (unsigned i = 0; i < n; i++)
		b[1 + i] = buf[i];
	delay_us(GAP_US);
	int ret = i2c_xfer(BUS, ADDR, b, n + 1, NULL, 0);
	if (ret)
		errors++;
	return ret;
}

static void io_wait(unsigned ms)
{
	for (; ms; ms--) {
		wdt_feed();
		delay_ms(1);
	}
}

static const struct bq27421_io bus_io = { io_read, io_write, io_wait };

static void take(void)
{
	struct bq27421_reading r;
	read_t = time_ms();
	if (bq27421_read(&bus_io, &r)) {
		fails++;
		return;
	}
	fails = 0;
	if (r.flags != last_flags)
		log_printf("gauge: flags %04x%s, %u %% %u mV %d mA %d.%d C, %lu errors\n", r.flags,
			   r.flags & BQ27421_FLAG_ITPOR ? " (lost its cell data)" : "", r.soc,
			   r.voltage_mv, r.avg_ma, r.decidegrees / 10,
			   (r.decidegrees < 0 ? -r.decidegrees : r.decidegrees) % 10, errors);
	last_flags = r.flags;
	if (!checked) {
		checked = true;
		uint32_t pmic_mv = pmic_battery_mv();
		faulty = !r.soc && pmic_mv > FAULT_MV;
		if (faulty)
			log_printf("gauge: 0 %% at %lu mV, taken as a fault\n", pmic_mv);
	} else if (faulty && r.soc) {
		faulty = false;
		log_printf("gauge: %u %%, no longer a fault\n", r.soc);
	}
	last = (struct gauge_reading){ r.voltage_mv, faulty ? FAULT_SOC : r.soc, -r.avg_ma * 1000,
				       r.decidegrees, read_t };
	have = true;
}

static bool start(void)
{
	uint16_t type = 0, status = 0;
	int ret = bq27421_probe(&bus_io, &type, &status);
	if (ret) {
		log_printf("gauge: no bq27421 (%d, type %04x, %lu errors)\n", ret, type, errors);
		return false;
	}
	ready = true;
	log_printf("gauge: bq27421, control status %04x%s%s\n", status,
		   status & BQ27421_STATUS_SS ? ", sealed" : "",
		   status & BQ27421_STATUS_INITCOMP ? "" : ", not initialised");
	if (!(status & BQ27421_STATUS_SS) && bq27421_seal(&bus_io))
		log_printf("gauge: could not seal\n");
	take();
	return true;
}

static bool bq27421_init(void)
{
	if (i2c_init(BUS, board->gauge.i2c.sda, board->gauge.i2c.scl, board->gauge.i2c.func,
		     BUS_HZ))
		return false;
	return start();
}

static void bq27421_poll(bool now)
{
	if (!ready) {
		start();
		return;
	}
	if (!have || now || time_ms() - read_t >= MIN_READ_MS)
		take();
}

static bool bq27421_get(struct gauge_reading *g)
{
	if (!have || fails >= FAILS_STALE)
		return false;
	*g = last;
	return true;
}

static void bq27421_power_off(void)
{
	if (!ready)
		return;
	int ret = bq27421_power_off_data(&bus_io);
	log_printf("gauge: set up for power off%s (%d)\n", ret ? " failed" : "", ret);
}

const struct gauge_driver gauge_bq27421 = {
	.init = bq27421_init,
	.poll = bq27421_poll,
	.read = bq27421_get,
	.power_off = bq27421_power_off,
};
