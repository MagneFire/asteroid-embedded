/* The BG's power setup and sleeps on faked clocks and power domains. */
#include <stdio.h>
#include <string.h>
#include "soc/qcc1110/power.c"
#include "check.h"

struct reg {
	uint32_t addr, value;
};

static struct reg regs[64];
static unsigned reg_count;
static struct reg writes[64];
static unsigned write_count, waits, waited_at;
static unsigned spi_suspends, i2c_suspends;
static uint32_t at_wait[6];
static uint32_t domain_after = DOMAIN_ACTIVE;
static bool is_stuck;

static uint32_t *find(uint32_t addr)
{
	for (unsigned i = 0; i < reg_count; i++)
		if (regs[i].addr == addr)
			return &regs[i].value;
	CHECK(reg_count < ARRAY_SIZE(regs));
	regs[reg_count].addr = addr;
	return &regs[reg_count++].value;
}

static void set_domain(unsigned shift, uint32_t status)
{
	uint32_t *all = find(DOMAIN_STATUS);
	*all = (*all & ~(0xfu << shift)) | status << shift;
}

static void request_domain(unsigned shift, uint32_t value)
{
	uint32_t status = *find(DOMAIN_STATUS) >> shift & 0xf;
	if (value == REQUEST_OFF) {
		CHECK(status == DOMAIN_ACTIVE);
		set_domain(shift, DOMAIN_OFF);
	} else {
		CHECK(value == (status == DOMAIN_RETAINED ? REQUEST_RESUME : REQUEST_START));
		if (!is_stuck)
			set_domain(shift, DOMAIN_ACTIVE);
	}
}

uint32_t readl(uint32_t addr)
{
	return *find(addr);
}

void writel(uint32_t value, uint32_t addr)
{
	writes[write_count++ % ARRAY_SIZE(writes)] = (struct reg){ addr, value };
	*find(addr) = value;
	if (addr == main_domain.request)
		request_domain(0, value);
	for (unsigned i = 0; i < ARRAY_SIZE(unused_domains); i++)
		if (addr == unused_domains[i].request)
			request_domain(unused_domains[i].shift, value);
}

/* Right before the core waits. */
void dsb(void)
{
	static const uint32_t addrs[] = { CLK_OSC,   CLK_SOURCE, CLK_HOLD,
					  CLK_GATES, SCB_SCR,    DOMAIN_SLEEP };
	waits++;
	waited_at = write_count;
	for (unsigned i = 0; i < ARRAY_SIZE(addrs); i++)
		at_wait[i] = readl(addrs[i]);
	if (at_wait[4] & SLEEPDEEP)
		set_domain(0, domain_after);
}

void dmb(void)
{
}

void delay_us(uint32_t duration_us)
{
	CHECK(!(*find(FUSE_POWER) & FUSE_POWER_DOWN) && *find(FUSE_GATE) == 2);
}

uint32_t time_us(void)
{
	return 0;
}

void spi_suspend(void)
{
	CHECK(*find(CLK_GATES) & GATE_MASTERS);
	spi_suspends++;
}

void i2c_suspend(void)
{
	CHECK(*find(CLK_GATES) & GATE_MASTERS);
	i2c_suspends++;
}

static void reset(void)
{
	memset(regs, 0, sizeof regs);
	reg_count = write_count = waits = 0;
	failed = is_stuck = false;
	domain_after = DOMAIN_ACTIVE;
	*find(CLK_OSC) = 1;
	*find(CLK_SOURCE) = 0x1003;
	*find(CLK_HOLD) = 0x40;
	*find(CLK_GATES) = 0x100 | GATE_MASTERS | GATE_TIMERS;
	*find(DOMAIN_STATUS) = 0x9aa9;
}

static void check_writes(const struct reg *wanted, unsigned count)
{
	CHECKF(write_count == count, "%u writes, not %u", write_count, count);
	for (unsigned i = 0; i < count; i++)
		CHECKF(writes[i].addr == wanted[i].addr && writes[i].value == wanted[i].value,
		       "write %u: %08x = %x", i, writes[i].addr, writes[i].value);
}

static void test_init(void)
{
	reset();
	*find(CLK_SOURCE) = 3;
	*find(CLK_HOLD) = 0x78;
	*find(FUSE_POWER) = BIT(20) | 5;
	/* 3 and -2, with the lower sleep voltage for the first only. */
	*find(0xa0000004) = BIT(27);
	*find(0xa000001c) = 3u << 21 | 0x12u << 26;
	CHECK(!power_can_sleep_deep());
	power_init();
	CHECK(power_can_sleep_deep());
	CHECK(*find(0xa0020000) == 3 && *find(0xa002000c) == 0x40 && *find(0xa0020018) == 1 &&
	      *find(0xa0040018) == 7);
	CHECK(*find(0xa0020008) == 0x1003);
	CHECK(*find(0xa0040304) == 93 && *find(0xa0040404) == 88);
	CHECK(*find(0xa0040308) == 0x2c + 3 && *find(0xa0040408) == 0x34 - 2);
	CHECK(*find(0xa0010064) == BIT(20) && !*find(0xa0020028) && !*find(0xa00200e8));
	CHECK(*find(DOMAIN_STATUS) == 0x1119);
}

static void prepare(void)
{
	reset();
	*find(CLK_OSC) = 3;
	*find(DOMAIN_STATUS) = 0x1119;
}

static void test_deep(void)
{
	static const struct reg wanted[] = {
		{ 0xa0020034, 0x100 },  { 0xa0010028, 2 },      { 0xe000ed10, 4 },
		{ 0xa0010038, 8 },      { 0xa0020008, 0x101f }, { 0xa002000c, 0x47 },
		{ 0xa0020008, 0x1003 }, { 0xa002000c, 0x40 },   { 0xa0020034, 0x124 },
	};
	uint32_t sleeps = power_get_deep_sleeps();
	prepare();
	power_sleep_deep();
	CHECK(waits == 1 && waited_at == 6 && power_get_deep_sleeps() == sleeps + 1);
	CHECK(spi_suspends == 1 && i2c_suspends == 1);
	/* The AP does not wait for the fast oscillator to start again. */
	CHECK(at_wait[0] == 3);
	check_writes(wanted, ARRAY_SIZE(wanted));
	CHECK(power_can_sleep_deep());
}

/* The peripherals may only get their clock once their domain is back. */
static void test_domain(void)
{
	static const struct {
		uint32_t status, request;
	} cases[] = { { DOMAIN_OFF, 4 }, { DOMAIN_RETAINED, 8 } };

	for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
		prepare();
		domain_after = cases[i].status;
		power_sleep_deep();
		CHECK(writes[write_count - 2].addr == 0xa0010028 &&
		      writes[write_count - 2].value == cases[i].request);
		CHECK(writes[write_count - 1].addr == CLK_GATES && power_can_sleep_deep());
	}
	prepare();
	domain_after = DOMAIN_OFF;
	is_stuck = true;
	power_sleep_deep();
	CHECK(!power_can_sleep_deep());
}

static void test_other_clock(void)
{
	prepare();
	*find(CLK_SOURCE) = 0x1101;
	power_sleep_deep();
	CHECK(waits == 1 && at_wait[0] == 3 && at_wait[1] == 0x1101 && at_wait[2] == 0x40);
	CHECK((at_wait[4] & SLEEPDEEP) && at_wait[5] == 8);
	/* Another domain that is still on needs the clock too. */
	prepare();
	set_domain(4, DOMAIN_ACTIVE);
	power_sleep_deep();
	CHECK(waits == 1 && at_wait[0] == 3 && at_wait[1] == 0x1003 && !at_wait[5]);
}

static void test_light(void)
{
	prepare();
	*find(SCB_SCR) = SLEEPDEEP | 0x10;
	power_sleep_light();
	CHECK(waits == 1 && at_wait[4] == 0x10 && write_count == 1);
}

int main(void)
{
	test_init();
	test_deep();
	test_domain();
	test_other_clock();
	test_light();
	printf("bg_power_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
