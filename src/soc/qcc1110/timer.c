/* Time from the free-running 32764 Hz counter, which keeps going in sleep,
 * and the one compare register that ends a sleep. */
#include "asteroid.h"

#define COUNTER       0x40030000u
#define COUNTER_CLEAR 0xa0010040u
#define WAKE_SYNC     0xa0010044u
#define WAKE_CTRL     0xa001004cu
#define WAKE_MATCH    0xa0010050u
#define WAKE_STATUS   0xa0010054u
#define SYNC_IDLE     0xfffffff0u
#define WAKE_ARM      1u
#define WAKE_ACK      2u
#define WAKE_WRITABLE BIT(1)
#define SPINS_MAX     100000
/* A match this close may pass before it is armed. */
#define SLEEP_TICKS_MIN 8

static uint32_t last_low, high;

/* It reads as 0 while it is being taken over from the slow clock, and any
 * read may catch it changing. */
static uint32_t read_counter(void)
{
	uint32_t before = readl(COUNTER);
	for (unsigned i = 0; i < SPINS_MAX; i++) {
		uint32_t count = readl(COUNTER);
		if (count && count == before)
			return count;
		before = count;
	}
	return before;
}

static bool wait_register(uint32_t addr, uint32_t mask, uint32_t want)
{
	for (unsigned i = 0; i < SPINS_MAX; i++)
		if ((readl(addr) & mask) == want)
			return true;
	return false;
}

static void wake_irq(void)
{
	writel(WAKE_ACK, WAKE_CTRL);
	writel(0, WAKE_CTRL);
}

void timer_init(void)
{
	writel(WAKE_ACK, WAKE_CTRL);
	writel(SYNC_IDLE, WAKE_SYNC);
	(void)wait_register(WAKE_SYNC, UINT32_MAX, SYNC_IDLE);
	writel(1, COUNTER_CLEAR);
	/* It takes some ticks, and time must not start from the old count. */
	(void)wait_register(COUNTER, UINT32_MAX, 0);
	last_low = high = 0;
	irq_attach(IRQ_WAKE, wake_irq);
}

/* The main loop asks far more often than the 36 hours the counter takes to
 * wrap. */
uint64_t timer_count(void)
{
	uint32_t state = irq_save();
	uint32_t low = read_counter();
	if (low < last_low)
		high++;
	last_low = low;
	uint64_t count = (uint64_t)high << 32 | low;
	irq_restore(state);
	return count;
}

uint32_t timer_hz(void)
{
	return TIMER_RATE_HZ;
}

uint32_t time_ms(void)
{
	return (uint32_t)(timer_count() * 1000 / TIMER_RATE_HZ);
}

uint32_t time_us(void)
{
	return (uint32_t)(timer_count() * 1000000 / TIMER_RATE_HZ);
}

void delay_us(uint32_t duration_us)
{
	uint32_t start = read_counter();
	/* One more, as the current tick is not a whole one. */
	uint32_t ticks = (uint32_t)((uint64_t)duration_us * TIMER_RATE_HZ / 1000000) + 2;
	while (read_counter() - start < ticks)
		;
}

void delay_ms(uint32_t duration_ms)
{
	while (duration_ms--) {
		delay_us(1000);
		wdt_feed();
	}
}

static void wait_for_irq(void)
{
	/* Clocks gated only: the slave has to answer the AP meanwhile. */
	writel(readl(SCB_SCR) & ~SLEEPDEEP, SCB_SCR);
	dsb();
	wfi();
	isb();
}

void timer_sleep(uint32_t duration_ms, bool (*is_busy)(void))
{
	uint32_t ticks = duration_ms * TIMER_RATE_HZ / 1000;
	if (ticks < SLEEP_TICKS_MIN)
		return;
	uint32_t state = irq_save();
	uint32_t start = read_counter();
	bool armed = wait_register(WAKE_STATUS, WAKE_WRITABLE, WAKE_WRITABLE);
	if (armed) {
		writel(start + ticks, WAKE_MATCH);
		writel(WAKE_ARM, WAKE_CTRL);
	}
	if (armed && !is_busy() && read_counter() - start < ticks - 2)
		wait_for_irq();
	irq_restore(state);
	/* Another interrupt may have ended the sleep. */
	writel(WAKE_ACK, WAKE_CTRL);
	writel(0, WAKE_CTRL);
}
