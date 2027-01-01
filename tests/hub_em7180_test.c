/* The EM7180 without its supply: voted off again, and the bus is not used. */
#include "board/board.h"
#include "sensors/hub_em7180.c"
#include "check.h"

static const struct board test_board = { .hub_pins = { .ldo = PMU_REG_GP1 } };
const struct board *board = &test_board;

static bool supplied, supply_fails;
static unsigned bus_inits;

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	CHECK(regulator == PMU_REG_GP1);
	supplied = true;
	return supply_fails ? -EIO : 0;
}

int regulator_disable(uint32_t regulator)
{
	CHECK(regulator == PMU_REG_GP1);
	supplied = false;
	return 0;
}

unsigned gpio_get(unsigned gpio)
{
	return 0;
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

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	bus_inits++;
	return -EIO;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	     uint8_t *read_buf, unsigned read_len)
{
	CHECK(false);
	return -EIO;
}

const void *firmware_get(const char *name, uint32_t *size)
{
	return NULL;
}

const struct emmc_info *emmc_get_card(void)
{
	static const struct emmc_info card;
	return &card;
}

int emmc_init(bool fast)
{
	return -EIO;
}

int emmc_read(uint32_t lba, uint32_t count, void *buf)
{
	return -EIO;
}

int emmc_part_scan(void)
{
	return -EIO;
}

unsigned emmc_part_get_count(void)
{
	return 0;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	return -EIO;
}

int main(void)
{
	supply_fails = true;
	CHECK(!em7180_init() && state == S_FAILED && !supplied && !bus_inits);
	supply_fails = false;
	CHECK(!em7180_init() && supplied && bus_inits == 1);
	return failures != 0;
}
