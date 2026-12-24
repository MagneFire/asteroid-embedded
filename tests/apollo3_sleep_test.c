/* The Apollo3's idle against pad interrupts that only set a flag. */
#include <stdio.h>
#include "sched.h"
#include "companion/link.h"
#include "check.h"

const struct board *board;
volatile unsigned irq_last;
static unsigned barriers;
static bool pad_late, pad_waiting, posted, debugger;
static void (*pad_irq)(void);

void irq_attach(unsigned id, void (*fn)(void))
{
	pad_irq = fn;
}

uint32_t readl(uint32_t a)
{
	return 0;
}

void writel(uint32_t v, uint32_t a)
{
}

void dsb(void)
{
	barriers++;
}

void dmb(void)
{
}

void delay_us(uint32_t us)
{
}

uint32_t irq_save(void)
{
	return 0;
}

void irq_restore(uint32_t flags)
{
}

void irq_disable(void)
{
	if (pad_late)
		pad_irq();
	pad_late = false;
}

void irq_enable(void)
{
	if (pad_waiting)
		pad_irq();
	pad_waiting = false;
}

bool sched_pending(void)
{
	return posted;
}

bool swd_wanted(void)
{
	return debugger;
}

uint32_t link_next_ms(void)
{
	return UINT32_MAX;
}

void timer_wake_within(uint32_t ms)
{
}

static bool sleeps(void)
{
	unsigned before = barriers;
	cpu_idle(true);
	return barriers != before;
}

int main(void)
{
	gpio_irq_init();
	CHECK(sleeps());

	pad_irq();
	CHECK(!sleeps());
	CHECK(sleeps());
	pad_late = true;
	CHECK(!sleeps());
	CHECK(sleeps());

	pad_waiting = true;
	CHECK(sleeps());
	CHECK(sleeps());

	posted = true;
	CHECK(!sleeps());
	posted = false;

	/* With a debugger the idle spins: a miss hangs here. */
	debugger = true;
	pad_irq();
	CHECK(!sleeps());
	CHECK(!gpio_irq_taken);

	if (failures)
		printf("apollo3_sleep_test: %d failures\n", failures);
	else
		printf("apollo3_sleep_test: ok\n");
	return failures != 0;
}
