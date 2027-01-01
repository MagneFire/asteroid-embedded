/* ARM generic timer. CNTFRQ is set by the secure world (19.2 MHz) and is
 * read-only here. A 1 ms tick on the non-secure physical timer wakes the
 * main loop out of WFI; time stamps read the counter directly. The
 * timer's PPIs are wired as 18 (secure) and 19 (non-secure) on these SoCs,
 * not the architectural 29 and 30.
 * The SDA429W uses the virtual timer and counter instead, PPI 20: its
 * secure world may keep the physical timer to itself, and the two
 * counters can be apart. */
#include "asteroid.h"
#include "prof.h"

static uint32_t rate_hz = 19200000;
static volatile uint32_t ticks;
static uint32_t period_ms = 1;
static void (*volatile tick_hook)(void);

void timer_set_hook(void (*fn)(void))
{
	tick_hook = fn;
}

static inline uint64_t cnt_now(void)
{
	uint32_t lo, hi;
	if (chip_is_429())
		__asm__ volatile("mrrc p15, 1, %0, %1, c14" : "=r"(lo), "=r"(hi)); /* CNTVCT */
	else
		__asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi)); /* CNTPCT */
	return ((uint64_t)hi << 32) | lo;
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

/* By the compare value: TVAL is a signed 32-bit count, under two minutes. */
static void arm_in(uint32_t ms)
{
	uint64_t cval = cnt_now() + (uint64_t)(ms ? ms : 1) * rate_hz / 1000;
	uint32_t low = (uint32_t)cval, high = (uint32_t)(cval >> 32);
	if (chip_is_429())
		__asm__ volatile("mcrr p15, 3, %0, %1, c14" ::"r"(low), "r"(high)); /* CNTV_CVAL */
	else
		__asm__ volatile("mcrr p15, 2, %0, %1, c14" ::"r"(low), "r"(high)); /* CNTP_CVAL */
}

uint64_t timer_read_deadline(void)
{
	uint32_t low, high;
	if (chip_is_429())
		__asm__ volatile("mrrc p15, 3, %0, %1, c14"
				 : "=r"(low), "=r"(high)); /* CNTV_CVAL */
	else
		__asm__ volatile("mrrc p15, 2, %0, %1, c14"
				 : "=r"(low), "=r"(high)); /* CNTP_CVAL */
	return ((uint64_t)high << 32) | low;
}

void timer_next(uint32_t ms)
{
	arm_in(ms);
}

static void tick_irq(void)
{
	arm_in(period_ms);
	ticks++;
	prof_sample();
	void (*fn)(void) = tick_hook;
	if (fn)
		fn();
}

static void enable_in(uint32_t tval)
{
	uint32_t ctl = 1;
	if (chip_is_429()) {
		__asm__ volatile("mcr p15, 0, %0, c14, c3, 0" ::"r"(tval)); /* CNTV_TVAL */
		__asm__ volatile("mcr p15, 0, %0, c14, c3, 1" ::"r"(ctl));  /* CNTV_CTL */
	} else {
		__asm__ volatile("mcr p15, 0, %0, c14, c2, 0" ::"r"(tval)); /* CNTP_TVAL */
		__asm__ volatile("mcr p15, 0, %0, c14, c2, 1" ::"r"(ctl));  /* CNTP_CTL */
	}
}

void timer_stop(void)
{
	if (chip_is_429())
		__asm__ volatile("mcr p15, 0, %0, c14, c3, 1" ::"r"(0)); /* CNTV_CTL */
	else
		__asm__ volatile("mcr p15, 0, %0, c14, c2, 1" ::"r"(0)); /* CNTP_CTL */
}

/* After a power collapse: the core's timer starts out disabled. */
void timer_resume(void)
{
	enable_in(1);
}

void timer_init(void)
{
	uint32_t frq;
	__asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(frq)); /* CNTFRQ */
	if (frq)
		rate_hz = frq;
	enable_in(rate_hz / 1000);
	if (chip_is_429()) {
		irq_attach(IRQ_PPI_VTIMER, tick_irq);
		return;
	}
	irq_attach(IRQ_PPI_TIMER, tick_irq);
	irq_attach(IRQ_PPI_TIMER_S, tick_irq);
}
