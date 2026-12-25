/* The Apollo3's idle against pad interrupts, one round of the main loop
 * at a time. */
#include <stdio.h>
#include "sched.h"
#include "companion/link.h"
#include "check.h"

const struct board *board;
volatile unsigned irq_last;
static unsigned barriers;
static bool pad_late, pad_waiting, debugger;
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

uint32_t time_us(void)
{
	return 0;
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

static bool task_run(uint32_t now)
{
	return false;
}

static struct sched_task task = { .name = "task", .run = task_run };

static bool sleeps(void)
{
	unsigned before = barriers;
	cpu_idle(true);
	return barriers != before;
}

/* A round in which the pad interrupts after its driver was polled. */
static bool sleeps_after_irq(void)
{
	sched_begin();
	pad_irq();
	return sleeps();
}

static bool sleeps_next(void)
{
	sched_begin();
	return sleeps();
}

int main(void)
{
	gpio_irq_init();
	CHECK(sleeps_next());

	CHECK(!sleeps_after_irq());
	CHECK(sleeps_next());
	pad_late = true;
	CHECK(!sleeps_next());
	CHECK(sleeps_next());

	/* The interrupt that ends the sleep costs no extra round. */
	pad_waiting = true;
	CHECK(sleeps_next());
	CHECK(sleeps_next());

	sched_add(&task);
	sched_post(&task);
	CHECK(!sleeps_next());
	sched_run(0);
	CHECK(sleeps_next());

	/* With a debugger the idle spins: a miss hangs here. */
	debugger = true;
	CHECK(!sleeps_after_irq());

	if (failures)
		printf("apollo3_sleep_test: %d failures\n", failures);
	else
		printf("apollo3_sleep_test: ok\n");
	return failures != 0;
}
