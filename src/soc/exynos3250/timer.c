/* Nothing says the secure side set the architected timer's frequency, so the MCT it is. */
#include "asteroid.h"
#include "prof.h"

#define G_CNT_L     (MCT_BASE + 0x100)
#define G_CNT_U     (MCT_BASE + 0x104)
#define G_COMP0_L   (MCT_BASE + 0x200)
#define G_COMP0_U   (MCT_BASE + 0x204)
#define G_TCON      (MCT_BASE + 0x240)
#define G_INT_CSTAT (MCT_BASE + 0x244)
#define G_INT_ENB   (MCT_BASE + 0x248)
#define G_WSTAT     (MCT_BASE + 0x24c)

#define TCON_COMP0_EN BIT(0)
#define TCON_START    BIT(8)
#define WSTAT_COMP0_L BIT(0)
#define WSTAT_COMP0_U BIT(1)
#define WSTAT_TCON    BIT(16)
#define INT_COMP0     BIT(0)

#define WSTAT_READS 100000
/* 50 us ahead: a compare value already passed only matches after the counter wraps. */
#define MIN_COUNTS (XUSBXTI_HZ / 20000)

static const uint32_t rate_hz = XUSBXTI_HZ;
static volatile uint32_t ticks;
static uint32_t period_ms = 1;
static void (*volatile tick_hook)(void);

void timer_set_hook(void (*fn)(void))
{
	tick_hook = fn;
}

static void mct_write(uint32_t v, uint32_t reg, uint32_t wstat)
{
	writel(v, reg);
	for (unsigned i = 0; i < WSTAT_READS; i++)
		if (readl(G_WSTAT) & wstat) {
			writel(wstat, G_WSTAT);
			return;
		}
}

/* The counter stops and starts over in a sleep. */
static uint64_t base, due;

static uint64_t cnt_raw(void)
{
	uint32_t hi, lo;
	do {
		hi = readl(G_CNT_U);
		lo = readl(G_CNT_L);
	} while (readl(G_CNT_U) != hi);
	return (uint64_t)hi << 32 | lo;
}

static uint64_t cnt_now(void)
{
	return cnt_raw() + base;
}

uint64_t timer_count(void)
{
	return cnt_now();
}

uint32_t timer_hz(void)
{
	return rate_hz;
}

uint32_t timer_ticks(void)
{
	return ticks;
}

static uint32_t count_to(uint64_t count, uint32_t per_s)
{
	return (uint32_t)(count / rate_hz * per_s + count % rate_hz * per_s / rate_hz);
}

uint32_t time_ms(void)
{
	return count_to(cnt_now(), 1000);
}

uint32_t time_us(void)
{
	return count_to(cnt_now(), 1000000);
}

void delay_us(uint32_t us)
{
	uint64_t end = cnt_now() + (uint64_t)us * rate_hz / 1000000;
	while (cnt_now() < end)
		;
}

void delay_ms(uint32_t ms)
{
	delay_us(ms * 1000);
}

void timer_set_period(uint32_t ms)
{
	period_ms = ms ? ms : 1;
}

/* With interrupts masked. */
static void arm_in(uint32_t ms)
{
	uint64_t counts = (uint64_t)(ms ? ms : 1) * rate_hz / 1000;
	for (;;) {
		uint32_t tcon = readl(G_TCON);
		mct_write(tcon & ~TCON_COMP0_EN, G_TCON, WSTAT_TCON);
		writel(INT_COMP0, G_INT_CSTAT);
		uint64_t at = cnt_raw() + counts;
		due = at + base;
		mct_write((uint32_t)at, G_COMP0_L, WSTAT_COMP0_L);
		mct_write((uint32_t)(at >> 32), G_COMP0_U, WSTAT_COMP0_U);
		mct_write(tcon | TCON_COMP0_EN, G_TCON, WSTAT_TCON);
		if (cnt_raw() < at || (readl(G_INT_CSTAT) & INT_COMP0))
			return;
		counts = MIN_COUNTS;
	}
}

void timer_next(uint32_t ms)
{
	uint32_t flags = irq_save();
	arm_in(ms);
	irq_restore(flags);
}

static void tick_irq(void)
{
	writel(INT_COMP0, G_INT_CSTAT);
	arm_in(period_ms);
	ticks++;
	prof_sample();
	wdt_tick();
	void (*fn)(void) = tick_hook;
	if (fn)
		fn();
}

/* The counter keeps running for delays. */
void timer_stop(void)
{
	mct_write(readl(G_TCON) & ~TCON_COMP0_EN, G_TCON, WSTAT_TCON);
	writel(0, G_INT_ENB);
	writel(INT_COMP0, G_INT_CSTAT);
}

void timer_resume(void)
{
}

uint32_t timer_get_left_ms(void)
{
	uint64_t now = cnt_now();
	return due > now ? count_to(due - now, 1000) : 0;
}

static void start(void)
{
	writel(readl(CMU_GATE_IP_PERIR) | GATE_MCT, CMU_GATE_IP_PERIR);
	uint32_t tcon = readl(G_TCON);
	if (!(tcon & TCON_START))
		mct_write(tcon | TCON_START, G_TCON, WSTAT_TCON);
	writel(INT_COMP0, G_INT_ENB);
}

void timer_restart(uint64_t count)
{
	start();
	base = count - cnt_raw();
	arm_in(1);
}

void timer_advance(uint32_t elapsed_ms)
{
	base += (uint64_t)elapsed_ms * rate_hz / 1000;
}

void timer_init(void)
{
	start();
	arm_in(period_ms);
	irq_attach(IRQ_MCT_G0, tick_irq);
}
