#include <stdarg.h>
#include <string.h>
#include "board/board.h"
#include "check.h"
#include "soc/charger_max77836.c"

static uint8_t regs[0x20];
static unsigned lose_writes, off_writes, logged, setups_on;
static bool cable = true, temp_read = true;
static int temp_now = 250;
static uint32_t now;
static char said[160];

static bool gauge_init(void)
{
	return true;
}

static bool gauge_read(struct gauge_reading *g)
{
	*g = (struct gauge_reading){ .voltage_mv = 3900, .percent = 50 };
	return true;
}

static void gauge_poll(bool poll_now)
{
}

static const struct gauge_driver fake_gauge = { .init = gauge_init,
						.poll = gauge_poll,
						.read = gauge_read };
static const struct board_reg setup[] = { { MAX77836_CHGCTRL4, 0x1f, 0x12 } };
static const struct board test_board = { .charger = { .setup = setup, .setup_n = 1 },
					 .fuel_gauge = &fake_gauge };
const struct board *board = &test_board;

uint32_t time_ms(void)
{
	return now;
}

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(said, sizeof said, fmt, ap);
	va_end(ap);
	logged++;
}

int max77836_read(uint8_t addr, uint8_t reg, uint8_t *v, unsigned n)
{
	memcpy(v, regs + reg, n);
	return 0;
}

int max77836_update(uint8_t addr, uint8_t reg, uint8_t mask, uint8_t v)
{
	if (lose_writes) {
		lose_writes--;
		return -1;
	}
	off_writes += reg == MAX77836_CHGCTRL2 && !v;
	setups_on += reg == MAX77836_CHGCTRL4 && (regs[MAX77836_CHGCTRL2] & MAX77836_CHGCTRL2_ON);
	regs[reg] = (uint8_t)((regs[reg] & ~mask) | v);
	return 0;
}

uint32_t max77836_get_errors(void)
{
	return 0;
}

bool max77836_is_present(void)
{
	return true;
}

bool max77836_is_on_usb(void)
{
	return true;
}

bool vbus_is_present(void)
{
	return cable;
}

void vbus_irq_init(void)
{
}

bool vbus_take_irq(void)
{
	return false;
}

bool pmic_measure_battery_temp(int *decidegrees)
{
	*decidegrees = temp_now;
	return temp_read;
}

void power_off_arm(void)
{
	CHECK(!"powered off");
}

void reboot(void)
{
	CHECK(!"rebooted");
	for (;;)
		;
}

static bool charging(void)
{
	return (regs[MAX77836_CHGCTRL2] & MAX77836_CHGCTRL2_ON) == MAX77836_CHGCTRL2_ON;
}

static void poll(uint32_t ms)
{
	now += ms;
	battery_max77836.poll();
}

int main(void)
{
	regs[MAX77836_CHGCTRL2] = MAX77836_CHGCTRL2_ON;
	regs[MAX77836_CHGCTRL4] = 0x1e;
	temp_now = 700;
	lose_writes = 1;
	battery_max77836.set_asleep(true);
	battery_max77836.init();
	CHECK(charging() && battery_max77836.is_charging() && battery_max77836.get_next_ms() == 1);
	lose_writes = 4;
	logged = 0;
	poll(1000);
	poll(1000);
	CHECK(charging() && battery_max77836.get_next_ms() == 1000);
	poll(1000);
	CHECK(!charging() && regs[MAX77836_CHGCTRL4] == 0x12 && !setups_on);
	CHECK(logged == 1);

	temp_now = 500;
	poll(30000);
	CHECK(!charging());
	cable = false;
	poll(1000);
	CHECK(!charging());
	cable = true;
	poll(1000);
	CHECK(charging() && battery_max77836.is_charging());

	temp_now = 250;
	poll(30000);
	logged = 0;
	for (unsigned i = 0; i < 10; i++) {
		temp_read = i & 1;
		poll(i ? 1000 : 30000);
		CHECK(!charging());
	}
	CHECK(logged == 2);
	poll(1000);
	CHECK(charging());

	temp_now = 600;
	poll(30000);
	CHECK(!charging());
	logged = off_writes = 0;
	for (unsigned i = 0; i < 3; i++) {
		poll(1000);
		regs[MAX77836_CHGCTRL2] |= MAX77836_CHGCTRL2_ON;
		poll(1000);
		CHECK(!charging() && !battery_max77836.is_charging());
	}
	CHECK(off_writes == 3 && logged == 1 && strstr(said, "by itself"));
	if (failures)
		printf("charger_max77836_test: %d failures\n", failures);
	return failures != 0;
}
