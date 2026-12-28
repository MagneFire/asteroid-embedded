/* No second stage, so the bark is the tick's. The PMU ignores the reset until told not to. */
#include "asteroid.h"

#define WTCON (WDT_BASE + 0x00)
#define WTDAT (WDT_BASE + 0x04)
#define WTCNT (WDT_BASE + 0x08)

#define WTCON_PRESCALE (0xffu << 8)
#define WTCON_ENABLE   BIT(5)
#define WTCON_DIV128   (3u << 3)
#define WTCON_RESET    BIT(0)
#define WTCON_COUNT    (WTCON_PRESCALE | WTCON_DIV128 | WTCON_ENABLE)

#define COUNT_MAX  WDT_COUNT_MAX
#define MEASURE_MS 20

static void (*bark_fn)(void);
static uint32_t rate_hz, bite_counts, bark_ms, fed_at;
static volatile bool armed;
static bool barked;

uint32_t wdt_get_hz(void)
{
	return rate_hz;
}

static void measure(void)
{
	writel(0, WTCON);
	writel(COUNT_MAX, WTDAT);
	writel(COUNT_MAX, WTCNT);
	writel(WTCON_COUNT, WTCON);
	delay_ms(MEASURE_MS);
	uint32_t gone = COUNT_MAX - readl(WTCNT);
	writel(0, WTCON);
	rate_hz = gone ? gone * (1000 / MEASURE_MS) : 1;
}

void wdt_feed(void)
{
	writel(bite_counts, WTCNT);
	fed_at = time_ms();
	barked = false;
}

void wdt_tick(void)
{
	if (!armed || barked || time_ms() - fed_at < bark_ms)
		return;
	barked = true;
	if (bark_fn)
		bark_fn();
}

static void reset_passes(bool on)
{
	uint32_t set = on ? 0 : PMU_SYS_WDTRESET;
	writel((readl(PMU_WDT_RESET_DISABLE) & ~PMU_SYS_WDTRESET) | set, PMU_WDT_RESET_DISABLE);
	writel((readl(PMU_WDT_RESET_MASK) & ~PMU_SYS_WDTRESET) | set, PMU_WDT_RESET_MASK);
}

void wdt_arm(uint32_t bark, uint32_t bite, void (*fn)(void))
{
	writel(readl(CMU_GATE_IP_PERIR) | GATE_WDT, CMU_GATE_IP_PERIR);
	if (!rate_hz)
		measure();
	uint32_t flags = irq_save();
	if (fn)
		bark_fn = fn;
	uint64_t c = (uint64_t)(bite > bark ? bite : bark) * rate_hz / 1000;
	bite_counts = c > COUNT_MAX ? COUNT_MAX : c ? (uint32_t)c : 1;
	bark_ms = bark;
	writel(bite_counts, WTDAT);
	wdt_feed();
	writel(WTCON_COUNT | WTCON_RESET, WTCON);
	reset_passes(true);
	armed = true;
	irq_restore(flags);
}

static void count_from(uint32_t counts)
{
	writel(counts, WTDAT);
	writel(counts, WTCNT);
	writel(WTCON_COUNT | WTCON_RESET, WTCON);
}

bool wdt_is_armed(void)
{
	return armed;
}

void wdt_guard(void)
{
	count_from(COUNT_MAX);
}

uint32_t wdt_get_guard_ms(void)
{
	return COUNT_MAX * 1000u / rate_hz;
}

/* The block may come back from the sleep counting. */
void wdt_sleep(void)
{
	writel(0, WTCON);
	reset_passes(false);
}

void wdt_unguard(bool was_armed)
{
	reset_passes(true);
	armed = was_armed;
	if (!armed) {
		writel(0, WTCON);
		return;
	}
	count_from(bite_counts);
	wdt_feed();
}

void wdt_stop(void)
{
	armed = false;
	writel(0, WTCON);
}
