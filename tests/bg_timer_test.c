/* When the BG's core may sleep, and how deep. */
#include <stdio.h>
#include "soc/qcc1110/timer.c"
#include "check.h"

static uint32_t counter = 1000, match;
static bool is_armed, is_writable = true, has_irq;
static unsigned light_sleeps, deep_sleeps, busy_ticks;

uint32_t readl(uint32_t addr)
{
	if (addr == WAKE_STATUS)
		return is_writable ? WAKE_WRITABLE : 0;
	CHECK(addr == COUNTER);
	return counter;
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == WAKE_MATCH)
		match = value;
	else if (addr == WAKE_CTRL)
		is_armed = value == WAKE_ARM;
}

void dsb(void)
{
}

void dmb(void)
{
}

void wdt_feed(void)
{
}

void irq_attach(unsigned irq_id, void (*handler)(void))
{
}

void power_sleep_light(void)
{
	CHECK(is_armed);
	light_sleeps++;
	counter = match;
}

void power_sleep_deep(void)
{
	CHECK(is_armed);
	deep_sleeps++;
	counter = match;
}

static bool is_busy(void)
{
	counter += busy_ticks;
	return has_irq;
}

int main(void)
{
	timer_sleep(500, SLEEP_DEEP, is_busy);
	CHECK(deep_sleeps == 1 && !light_sleeps && !is_armed && counter == 1000 + 16382);
	CHECK(timer_get_deep_ms() == 500 || timer_get_deep_ms() == 499);
	timer_sleep(50, SLEEP_LIGHT, is_busy);
	CHECK(deep_sleeps == 1 && light_sleeps == 1);
	/* An interrupt since the last pass. */
	has_irq = true;
	timer_sleep(500, SLEEP_DEEP, is_busy);
	has_irq = false;
	/* Nothing would end it. */
	is_writable = false;
	timer_sleep(500, SLEEP_DEEP, is_busy);
	is_writable = true;
	CHECK(deep_sleeps == 1 && light_sleeps == 1);
	/* Too little time left for the deep one, then for either. */
	busy_ticks = 16382 - DEEP_TICKS_MIN + 1;
	timer_sleep(500, SLEEP_DEEP, is_busy);
	CHECK(deep_sleeps == 1 && light_sleeps == 2);
	busy_ticks = 16382;
	timer_sleep(500, SLEEP_DEEP, is_busy);
	CHECK(deep_sleeps == 1 && light_sleeps == 2);
	printf("bg_timer_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
