/* The PM660's haptics block on faked SPMI registers: what init, a pulse,
 * a crown tick and a shorted motor write. */
#include <stdio.h>
#include <string.h>
#include "input/haptics_pm660.c"
#include "check.h"

static struct board test_board = { .motor_pins = { .vib_mv = 3200, .tick_mv = 1500 } };
const struct board *board = &test_board;

static uint8_t regs[0x100];
static uint32_t now, stuck_reg;
static bool is_pm660 = true, spmi_broken;

struct reg_write {
	uint8_t offset, value;
};
static struct reg_write writes[32];
static unsigned write_count;

uint32_t time_ms(void)
{
	return now;
}

void log_printf(const char *fmt, ...)
{
}

bool pmic_is_pm660(void)
{
	return is_pm660;
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned len)
{
	CHECK((addr & ~0xffu) == HAP_BASE);
	if (spmi_broken)
		return -EIO;
	memcpy(buf, &regs[addr & 0xff], len);
	return 0;
}

int spmi_write(uint32_t addr, const uint8_t *buf, unsigned len)
{
	CHECK((addr & ~0xffu) == HAP_BASE);
	if (spmi_broken)
		return -EIO;
	for (unsigned i = 0; i < len; i++) {
		CHECK(write_count < ARRAY_SIZE(writes));
		if (write_count < ARRAY_SIZE(writes))
			writes[write_count++] = (struct reg_write){ (uint8_t)(addr + i), buf[i] };
		if (addr + i != stuck_reg)
			regs[(addr + i) & 0xff] = buf[i];
	}
	return 0;
}

uint8_t pmic_read(uint32_t addr)
{
	uint8_t value = 0;
	spmi_read(addr, &value, 1);
	return value;
}

static bool took(const struct reg_write *expected, unsigned count)
{
	bool same = write_count == count && !memcmp(writes, expected, count * sizeof *expected);
	if (!same)
		for (unsigned i = 0; i < write_count; i++)
			printf("  %02x = %02x\n", writes[i].offset, writes[i].value);
	write_count = 0;
	return same;
}

#define TOOK(...)                                       \
	took((const struct reg_write[]){ __VA_ARGS__ }, \
	     sizeof((const struct reg_write[]){ __VA_ARGS__ }) / sizeof(struct reg_write))

static void restart(void)
{
	sched_clear();
	memset(regs, 0, sizeof regs);
	shorts = 0;
	write_count = 0;
}

static void test_init(void)
{
	restart();
	/* What a bootloader or another system may have left. */
	regs[0x46] = regs[0x70] = 0x80;
	regs[0x48] = 0x03;
	regs[0x4b] = 0xec;
	regs[0x4e] = 0x71;
	regs[0x51] = 0x1c;
	regs[0x5a] = 0x18;
	CHECK(motor_pm660_erm.init());
	CHECK(TOOK({ 0x70, 0x00 }, { 0x46, 0x00 }, { 0x4c, 0x01 }, { 0x52, 0x02 }, { 0x4a, 0xfd },
		   { 0x5a, 0x1b }, { 0x54, 0xd0 }, { 0x55, 0x07 }, { 0x4b, 0x6c }, { 0x48, 0x02 },
		   { 0x4e, 0x40 }, { 0x51, 0x36 }));

	restart();
	stuck_reg = HAP_VMAX_CFG;
	CHECK(!motor_pm660_erm.init());
	stuck_reg = 0;
	restart();
	spmi_broken = true;
	CHECK(!motor_pm660_erm.init() && !write_count);
	spmi_broken = false;
	is_pm660 = false;
	CHECK(!motor_pm660_erm.init() && !write_count);
	is_pm660 = true;
}

static void test_pulse(void)
{
	restart();
	CHECK(motor_pm660_erm.init());
	write_count = 0;
	motor_pm660_erm.set(true);
	CHECK(TOOK({ 0x46, 0x80 }, { 0x70, 0x80 }));
	motor_pm660_erm.set(false);
	CHECK(TOOK({ 0x70, 0x00 }));
	/* The block stays on for the last period, and longer for another pulse. */
	now += 10;
	sched_run(now);
	CHECK(!write_count && regs[0x46] == 0x80 && sched_get_next_ms(now) == 1);
	motor_pm660_erm.set(true);
	now += 100;
	sched_run(now);
	CHECK(regs[0x46] == 0x80 && regs[0x70] == 0x80);
	motor_pm660_erm.set(false);
	write_count = 0;
	now += 11;
	sched_run(now);
	CHECK(TOOK({ 0x46, 0x00 }));
	CHECK(sched_get_next_ms(now) == UINT32_MAX);
}

static void test_level(void)
{
	restart();
	CHECK(motor_pm660_erm.init());
	write_count = 0;
	/* Rounded down to 1392 and 3132 mV. */
	motor_pm660_erm.light(true);
	CHECK(TOOK({ 0x51, 0x18 }));
	motor_pm660_erm.light(false);
	CHECK(TOOK({ 0x51, 0x36 }));
	test_board.motor_pins.tick_mv = 0;
	motor_pm660_erm.light(true);
	CHECK(!write_count);
	test_board.motor_pins.tick_mv = 1500;
	CHECK(level_of(5000) == 31 && level_of(3596) == 31 && level_of(3595) == 30);
}

static void pulse(void)
{
	motor_pm660_erm.set(true);
	motor_pm660_erm.set(false);
}

static void test_short(void)
{
	restart();
	CHECK(motor_pm660_erm.init());
	for (unsigned i = 0; i < SHORTS_MAX; i++) {
		regs[0x0a] = STATUS1_SHORT;
		write_count = 0;
		pulse();
		CHECK(TOOK({ 0x46, 0x80 }, { 0x70, 0x80 }, { 0x70, 0x00 }, { 0x59, 0x01 }));
	}
	regs[0x0a] = 0;
	pulse();
	CHECK(!shorts);
	regs[0x0a] = STATUS1_SHORT;
	for (unsigned i = 0; i <= SHORTS_MAX; i++)
		pulse();
	now += 11;
	sched_run(now);
	write_count = 0;
	motor_pm660_erm.set(true);
	CHECK(!write_count && !regs[0x46] && !regs[0x70]);
}

int main(void)
{
	test_init();
	test_pulse();
	test_level();
	test_short();
	printf("haptics_pm660_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
