/* The motors with a supply of their own: one that does not come on is voted off again and leaves
 * the motor stopped, and the next pulse tries it again. */
#include "board/board.h"
#include "input/haptics_gp.c"
#include "input/haptics_ldo.c"
#include "check.h"

static struct board test_board = { .motor_pins = { .enable = 62,
						   .pwm_gpio = 33,
						   .pwm_n = 127,
						   .pwm_percent = 80,
						   .ldo = 28,
						   .ldo_uv = 3000000 } };
const struct board *board = &test_board;

static bool supplied, on_fails, off_fails, enabled;
static unsigned on_votes, off_votes, writes;

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	CHECK(regulator == 28 && voltage_uv == 3000000);
	on_votes++;
	supplied = true;
	return on_fails ? -EIO : 0;
}

int regulator_disable(uint32_t regulator)
{
	CHECK(regulator == 28 && !enabled);
	off_votes++;
	supplied = off_fails;
	return off_fails ? -EIO : 0;
}

void gpio_set(unsigned gpio, unsigned value)
{
	if (gpio == 62)
		enabled = value;
}

uint32_t readl(uint32_t addr)
{
	return 0;
}

void writel(uint32_t value, uint32_t addr)
{
	writes++;
}

static void supply_fails(const struct motor_driver *motor)
{
	on_votes = off_votes = writes = 0;
	on_fails = true;
	motor->set(true);
	CHECK(on_votes == 1 && off_votes == 1 && !supplied && !enabled && !writes);
	on_fails = false;
	motor->set(true);
	CHECK(on_votes == 2 && off_votes == 1 && supplied);
	off_fails = true;
	motor->set(false);
	CHECK(off_votes == 2 && !enabled);
	off_fails = false;
	motor->set(true);
	motor->set(false);
	CHECK(on_votes == 3 && off_votes == 3 && !supplied);
}

int main(void)
{
	CHECK(motor_gp_pwm.init() && motor_ldo.init());
	supply_fails(&motor_gp_pwm);
	supply_fails(&motor_ldo);
	motor_gp_pwm.set(true);
	CHECK(enabled && writes);
	return failures != 0;
}
