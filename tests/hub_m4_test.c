/* The M4 hub without its heart rate sensor's supply: it still starts, but is never told to start
 * the sensor, which would crash its firmware. */
#include "board/board.h"
#include "sensors/hub_m4.c"
#include "check.h"

static const struct board test_board = { .hub_pins = { .ldo = 19, .ldo_uv = 2850000 },
					 .hub_variant = &m4_smelt };
const struct board *board = &test_board;

static bool supply_fails;
static unsigned heart_writes, bus_inits;
static uint32_t now = 100000;

uint32_t time_ms(void)
{
	return now;
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void delay_us(uint32_t us)
{
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	CHECK(regulator == 19 && voltage_uv == 2850000);
	return supply_fails ? -EIO : 0;
}

void gpio_set(unsigned gpio, unsigned value)
{
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void gpio_irq_config(unsigned gpio, unsigned type, void (*fn)(unsigned gpio))
{
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
}

bool i2c_is_busy(unsigned bus)
{
	return false;
}

void i2c_poll(unsigned bus)
{
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	bus_inits++;
	return -EIO;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	     uint8_t *read_buf, unsigned read_len)
{
	if (write_buf[0] == V->heart || write_buf[0] == V->passive)
		heart_writes++;
	return 0;
}

uint32_t rtc_read(void)
{
	return 0;
}

void rtc_write(uint32_t secs)
{
}

static unsigned writes_with(bool fails)
{
	supply_fails = fails;
	bus_inits = 0;
	hub_m4.init();
	CHECK(bus_inits == 1);
	state = HUB_READY;
	heart_writes = 0;
	hub_m4.heart_rate_set_enabled(true);
	hub_m4.passive_set_enabled(true);
	now += RETRY_MS;
	write_heart(now);
	write_passive(now);
	unsigned count = heart_writes;
	CHECK(hub_m4.get_heart_rate(NULL, NULL) == HUB_NONE);
	hub_m4.heart_rate_set_enabled(false);
	hub_m4.passive_set_enabled(false);
	return count;
}

int main(void)
{
	CHECK(writes_with(true) == 0);
	CHECK(writes_with(false) == 2);
	return failures != 0;
}
