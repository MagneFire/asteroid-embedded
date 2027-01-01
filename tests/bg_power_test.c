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
static unsigned write_count, waits;
static uint32_t scr_at_wait;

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
		set_domain(shift, DOMAIN_ACTIVE);
	}
}

uint32_t readl(uint32_t addr)
{
	return *find(addr);
}

void writel(uint32_t value, uint32_t addr)
{
	write_count++;
	*find(addr) = value;
	for (unsigned i = 0; i < ARRAY_SIZE(unused_domains); i++)
		if (addr == unused_domains[i].request)
			request_domain(unused_domains[i].shift, value);
}

/* Right before the core waits. */
void dsb(void)
{
	waits++;
	scr_at_wait = readl(SCB_SCR);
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

static void reset(void)
{
	memset(regs, 0, sizeof regs);
	reg_count = write_count = waits = 0;
	*find(CLK_OSC) = 1;
	*find(CLK_SOURCE) = 0x1003;
	*find(CLK_HOLD) = 0x40;
	*find(CLK_GATES) = 0x100 | GATE_MASTERS | GATE_TIMERS;
	*find(DOMAIN_STATUS) = 0x9aa9;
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
	power_init();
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

static void test_light(void)
{
	prepare();
	*find(SCB_SCR) = SLEEPDEEP | 0x10;
	power_sleep_light();
	CHECK(waits == 1 && scr_at_wait == 0x10 && write_count == 1);
}

int main(void)
{
	test_init();
	test_light();
	printf("bg_power_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
