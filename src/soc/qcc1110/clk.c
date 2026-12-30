/* The boot ROM leaves the 40 MHz core clock running: only the blocks used
 * here have to be let through. */
#include "asteroid.h"

#define CLK_TIMER_GATES 0xa00200f8u

#define WDT_CTRL     0xa0010058u
#define WDT_BARK     0xa001005cu
#define WDT_BITE     0xa0010060u
#define WDT_START    3u
#define WDT_PET      BIT(1)
#define TICKS_PER_MS (TIMER_RATE_HZ / 1000)

void clk_init(void)
{
	writel(readl(CLK_GATES) | GATE_MASTERS | GATE_SLAVES | GATE_TIMERS, CLK_GATES);
	writel(readl(CLK_TIMER_GATES) | 0xff, CLK_TIMER_GATES);
}

void wdt_arm(uint32_t bark_ms, uint32_t bite_ms, void (*bark)(void))
{
	writel(bark_ms * TICKS_PER_MS, WDT_BARK);
	writel(bite_ms * TICKS_PER_MS, WDT_BITE);
	writel(WDT_START, WDT_CTRL);
	irq_unmask(IRQ_WDT_BARK);
}

void wdt_feed(void)
{
	writel(readl(WDT_CTRL) | WDT_PET, WDT_CTRL);
}
