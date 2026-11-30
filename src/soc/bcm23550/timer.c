/* Time comes from the hub timer, the one in the always-on domain: a
 * free-running counter with four compare channels and no reload. u-boot
 * leaves it on the 32 kHz clock; here it counts the 1 MHz clock made
 * from the crystal, so a count is a microsecond, or stays on 32 kHz if
 * it does not run on that. The 1 MHz clock stops with the crystal, which
 * is therefore kept on in idle. The counter is 32 bits wide and its
 * wraps, every 71 minutes, are counted as they are seen: by a tick at
 * the latest, which never waits for longer than a quarter of that.
 *
 * Channel 0 is the tick that wakes the main loop, channel 1 the
 * watchdog's. A channel's compare value and its enable cross into the
 * timer's clock domain, each taking a few of its clock's cycles, and are
 * waited for as the vendor's driver does. Whether a compare value behind
 * the counter matches at once or a wrap later is not known, so none is
 * set across the wrap or closer than those cycles. */
#include "asteroid.h"
#include "prof.h"

void hub_timer_arm(unsigned ch, uint32_t ms);
void hub_timer_stop(unsigned ch);
bool hub_timer_fired(unsigned ch);

#define STCS            (HUB_TIMER_BASE + 0x00)
#define STCLO           (HUB_TIMER_BASE + 0x04)
#define STCM(ch)        (HUB_TIMER_BASE + 0x0c + 4 * (ch))
#define STCS_MATCH(ch)  BIT(ch) /* written 1 to clear */
#define STCS_MATCHES    0xfu
#define STCS_ENABLE(ch) BIT(4 + (ch))
#define STCS_ACTIVE(ch) BIT(8 + (ch))  /* the enable, as the timer has it */
#define STCS_LOAD(ch)   BIT(12 + (ch)) /* the compare value is on its way */
#define CHANNELS        4

#define HUB_TIMER_WIDTH   (CHIPREG_BASE + 0xe8) /* 0 for 32 bits */
#define HUB_TIMER_POLICY  0x010
#define HUB_TIMER_POL_BIT BIT(6)
#define HUB_TIMER_CLKGATE 0x414
#define CLKGATE_EN        (BIT(0) | BIT(2))
#define CLKGATE_SW        (BIT(1) | BIT(3))
#define CLKGATE_RUNS      (BIT(16) | BIT(18))
#define HUB_TIMER_DIV     (KHUBAON_CCU_BASE + 0xa10)
#define DIV_SOURCE        3u
#define SOURCE_32K        0u
#define SOURCE_1M         1u
#define PERIPH_SEG_TRG    0xa40
#define HUB_TIMER_TRIGGER BIT(4)
#define SOFT_RSTN0        0x04
#define HUB_TIMER_RSTN    BIT(8)
#define CRYSTALCTL        (ROOT_CCU_BASE + 0xc60)
#define CRYSTAL_KEEP_IDLE BIT(27)

#define SYNC_READS  20000
#define START_READS 200000
#define COUNTS_MAX  0x40000000u

static uint32_t hz = SLEEP_CLK_HZ;
static uint32_t min_counts;
static uint32_t wraps, last;
static volatile uint32_t ticks;
/* The tick's period and when the next is due, in counts. */
static uint64_t period, due;

/* With interrupts masked. The counter is read across clock domains, so
 * a reading counts once it comes twice. */
static uint32_t count32(void)
{
	uint32_t now = readl(STCLO);
	for (unsigned i = 0; i < 100; i++) {
		uint32_t again = readl(STCLO);
		if (again == now)
			break;
		now = again;
	}
	if (now < last && last - now > 0x80000000u)
		wraps++;
	last = now;
	return now;
}

static uint64_t cnt_now(void)
{
	uint32_t flags = irq_save();
	uint32_t lo = count32();
	uint64_t now = (uint64_t)wraps << 32 | lo;
	irq_restore(flags);
	return now;
}

uint64_t timer_count(void)
{
	return cnt_now();
}

uint32_t timer_hz(void)
{
	return hz;
}

uint32_t timer_ticks(void)
{
	return ticks;
}

uint32_t time_ms(void)
{
	return (uint32_t)(cnt_now() * 1000 / hz);
}

uint32_t time_us(void)
{
	uint64_t now = cnt_now();
	return (uint32_t)(hz == 1000000 ? now : now * 1000000 / hz);
}

void delay_us(uint32_t us)
{
	uint64_t end = cnt_now() + (uint64_t)us * hz / 1000000 + 1;
	while (cnt_now() < end)
		;
}

void delay_ms(uint32_t ms)
{
	delay_us(ms * 1000);
}

static void sync(uint32_t mask, uint32_t want)
{
	for (unsigned i = 0; i < SYNC_READS && (readl(STCS) & mask) != want; i++)
		;
}

/* With interrupts masked from here on. Writing STCS, the other
 * channels' matches are written 0 and so kept. */
static void channel_stop(unsigned ch)
{
	uint32_t stcs = readl(STCS);
	if (stcs & STCS_ENABLE(ch))
		sync(STCS_ACTIVE(ch), STCS_ACTIVE(ch));
	writel((stcs & ~(STCS_MATCHES | STCS_ENABLE(ch))) | STCS_MATCH(ch), STCS);
	sync(STCS_ACTIVE(ch), 0);
}

static void channel_arm(unsigned ch, uint32_t counts)
{
	channel_stop(ch);
	uint32_t now = count32(), room = ~now;
	if (counts < min_counts)
		counts = min_counts;
	if (counts > room && room >= min_counts)
		counts = room;
	writel(now + counts, STCM(ch));
	sync(STCS_LOAD(ch), 0);
	writel((readl(STCS) & ~STCS_MATCHES) | STCS_ENABLE(ch), STCS);
}

static bool channel_fired(unsigned ch)
{
	if (!(readl(STCS) & STCS_MATCH(ch)))
		return false;
	channel_stop(ch);
	return true;
}

static uint64_t to_counts(uint32_t ms)
{
	return ((uint64_t)(ms ? ms : 1) * hz + 999) / 1000;
}

/* A channel for the watchdog: it may match early, and whoever it is for
 * looks at the time. */
void hub_timer_arm(unsigned ch, uint32_t ms)
{
	uint64_t counts = to_counts(ms);
	uint32_t flags = irq_save();
	channel_arm(ch, counts > COUNTS_MAX ? COUNTS_MAX : (uint32_t)counts);
	irq_restore(flags);
}

void hub_timer_stop(unsigned ch)
{
	uint32_t flags = irq_save();
	channel_stop(ch);
	irq_restore(flags);
}

bool hub_timer_fired(unsigned ch)
{
	uint32_t flags = irq_save();
	bool fired = channel_fired(ch);
	irq_restore(flags);
	return fired;
}

static void tick_arm(uint64_t now)
{
	uint64_t left = due > now ? due - now : 0;
	channel_arm(0, left > COUNTS_MAX ? COUNTS_MAX : (uint32_t)left);
}

void timer_set_period(uint32_t ms)
{
	uint32_t flags = irq_save();
	period = to_counts(ms);
	irq_restore(flags);
}

void timer_next(uint32_t ms)
{
	uint32_t flags = irq_save();
	uint64_t now = cnt_now();
	due = now + to_counts(ms);
	tick_arm(now);
	irq_restore(flags);
}

/* A match ahead of the tick is a step on the way to it. */
static void tick_irq(void)
{
	if (!channel_fired(0))
		return;
	uint64_t now = cnt_now();
	bool tick = now >= due;
	if (tick) {
		due += period;
		if (due <= now)
			due = now + period;
	}
	tick_arm(now);
	if (!tick)
		return;
	ticks++;
	prof_sample();
	wdt_tick();
}

void timer_resume(void)
{
}

/* The counter does not restart with its clock, so the timer is reset
 * as well. False if it does not count on the new clock. */
static bool source(uint32_t sel)
{
	writel((readl(HUB_TIMER_DIV) & ~DIV_SOURCE) | sel, HUB_TIMER_DIV);
	rst_assert(KHUBAON_RST_BASE, SOFT_RSTN0, HUB_TIMER_RSTN, true);
	rst_assert(KHUBAON_RST_BASE, SOFT_RSTN0, HUB_TIMER_RSTN, false);
	ccu_div_trigger(KHUBAON_CCU_BASE, PERIPH_SEG_TRG, HUB_TIMER_TRIGGER);
	if ((readl(HUB_TIMER_DIV) & DIV_SOURCE) != sel ||
	    (readl(KHUBAON_CCU_BASE + PERIPH_SEG_TRG) & HUB_TIMER_TRIGGER))
		return false;
	uint32_t start = readl(STCLO);
	for (unsigned i = 0; i < START_READS; i++)
		if (readl(STCLO) != start)
			return true;
	return false;
}

void timer_init(void)
{
	writel(0, HUB_TIMER_WIDTH);
	ccu_policy_mask(KHUBAON_CCU_BASE, HUB_TIMER_POLICY, HUB_TIMER_POL_BIT, true);
	ccu_unlock(KHUBAON_CCU_BASE);
	writel(readl(KHUBAON_CCU_BASE + HUB_TIMER_CLKGATE) | CLKGATE_SW,
	       KHUBAON_CCU_BASE + HUB_TIMER_CLKGATE);
	bool gated = ccu_gate(KHUBAON_CCU_BASE, HUB_TIMER_CLKGATE, CLKGATE_EN, CLKGATE_RUNS, true);
	ccu_unlock(ROOT_CCU_BASE);
	writel(readl(CRYSTALCTL) | CRYSTAL_KEEP_IDLE, CRYSTALCTL);
	bool xtal_kept = (readl(CRYSTALCTL) & CRYSTAL_KEEP_IDLE) != 0;
	ccu_lock(ROOT_CCU_BASE);
	bool running = false;
	if (gated && xtal_kept && source(SOURCE_1M)) {
		hz = 1000000;
		running = true;
	} else if (gated && source(SOURCE_32K)) {
		hz = SLEEP_CLK_HZ;
		running = true;
	}
	ccu_lock(KHUBAON_CCU_BASE);
	if (!running) {
		reboot_to_bootloader = true;
		reboot_fatal("hub timer stopped");
	}
	/* The vendor's driver keeps 6 counts ahead at 32 kHz. */
	min_counts = 6 + hz / 10000;
	for (unsigned ch = 0; ch < CHANNELS; ch++)
		channel_stop(ch);
	timer_set_period(1);
	timer_next(1);
	irq_attach(IRQ_HUB_TIMER0, tick_irq);
}
