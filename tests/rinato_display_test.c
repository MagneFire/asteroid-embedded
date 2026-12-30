/* rinato's panel: no wakeup or timeout is lost, and the brightness changes between two scans. */
#include <string.h>
#include "soc/mmu.h"
#include "check.h"

static uint32_t pixels[2 * 320 * 320];
#undef FB_BASE
#define FB_BASE ((uintptr_t)pixels)

static void core_rests(void);
#define wfi core_rests
#include "display/display_rinato.c"
#undef wfi

#define TE_US    5000u
#define FRAME_US 11270u
#define SCAN_US  16570u

static uint32_t clock_us, tick_ms, te_at, sent_at, rests, spins, hooks, rested_us;
static bool te_runs, frame_ends, masked, irq_context, ends_before_mask, done_flag;
static bool edge_before_mask, te_enabled, te_pending;
static uint32_t edge_at, writes, written_at;
static unsigned failing_ldo;
static bool writes_fail;
static uint32_t ldos_on, lcd0;

static void interrupts(void)
{
	while (te_runs && clock_us >= te_at) {
		te_pending = true;
		edge_at = te_at;
		te_at += SCAN_US;
	}
	if (te_pending && te_enabled && !masked && !irq_context)
		te_irq(TE_PIN);
}

uint32_t time_us(void)
{
	clock_us++;
	interrupts();
	return clock_us;
}

uint32_t time_ms(void)
{
	return clock_us / 1000;
}

uint32_t timer_get_left_ms(void)
{
	return tick_ms > 1 ? tick_ms : 0;
}

bool in_irq(void)
{
	return irq_context;
}

uint32_t irq_save(void)
{
	uint32_t was = masked;
	if (edge_before_mask && (armed || edge_due)) {
		edge_before_mask = false;
		bool sends = armed;
		te_irq(TE_PIN);
		done_flag = sends;
		sent_at = clock_us;
	}
	if (ends_before_mask && kicked && !armed) {
		ends_before_mask = false;
		done_flag = true;
		sent_at = clock_us;
	}
	masked = true;
	return was;
}

void irq_restore(uint32_t cpsr)
{
	masked = cpsr;
	interrupts();
}

/* The core wakes at the next tick or the tearing signal, whichever is first. */
static void core_rests(void)
{
	CHECK(masked && !irq_context);
	CHECK(armed || !done_flag);
	uint32_t next = (clock_us / 1000 + 1) * 1000;
	if (te_enabled && te_pending)
		next = clock_us;
	else if (te_runs && te_enabled && te_at < next)
		next = te_at;
	rested_us += next - clock_us;
	clock_us = next;
	rests++;
}

uint32_t readl(uint32_t addr)
{
	if (addr == PMU_LCD0_STATUS)
		return lcd0;
	if (addr != VIDINTCON1)
		return 0;
	spins++;
	if (frame_ends && kicked && clock_us - kicked_t >= FRAME_US && !done_flag) {
		done_flag = true;
		sent_at = clock_us;
	}
	return done_flag ? INT_I80_PENDING : 0;
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == VIDINTCON1 && value & INT_I80_PENDING)
		done_flag = false;
	if (addr == PMU_LCD0_CONFIG)
		lcd0 = value;
}

static void hook(void)
{
	hooks++;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	if (gpio == TE_PIN)
		te_enabled = enabled;
}

void gpio_irq_ack(unsigned pin)
{
	if (pin == TE_PIN)
		te_pending = false;
}

void gpio_irq_config(unsigned pin, unsigned type, void (*fn)(unsigned pin))
{
}

void gpio_set(unsigned pin, unsigned value)
{
}

int regulator_enable(unsigned regulator, uint32_t voltage_uv)
{
	if (regulator == failing_ldo)
		return -EIO;
	ldos_on |= BIT(regulator);
	return 0;
}

int regulator_disable(unsigned regulator)
{
	ldos_on &= ~BIT(regulator);
	return 0;
}

void dcache_clean_range(const void *addr, uint32_t size)
{
}

uint32_t cmu_read_mpll_hz(void)
{
	return 800000000;
}

bool dsim_start(void)
{
	return true;
}

void dsim_stop(void)
{
}

void dsim_hs(bool on)
{
}

void dsim_cmd_lp(bool on)
{
}

void dsim_frame_begin(void)
{
}

bool dsim_frame_sent(uint32_t timeout_us)
{
	return true;
}

int dsim_write(const uint8_t *data, unsigned len)
{
	CHECK(!armed && !kicked && !te_enabled);
	if (!writes++)
		written_at = clock_us;
	return writes_fail ? -EIO : 0;
}

int dsim_read(uint8_t cmd, uint8_t *buf, unsigned len)
{
	return -1;
}

static void frame(void)
{
	static const uint32_t picture[1];
	clock_us = 1000000;
	te_at = clock_us + TE_US;
	rests = spins = hooks = rested_us = timeouts = te_misses = misses = 0;
	armed = kicked = done_flag = masked = te_pending = false;
	push(picture);
	CHECK(armed);
	frame_wait();
	CHECK(!armed && !kicked && !masked);
}

/* Returns how long it took, in the middle of a scan and with the last edge still pending. */
static uint32_t brightness(uint8_t from, uint8_t to)
{
	level = from;
	gamma_sent = s6e63j0x03_get_gamma(from);
	white = s6e63j0x03_get_white(from, rev);
	clock_us = 1000000;
	edge_at = clock_us - FRAME_US;
	te_at = edge_at + SCAN_US;
	te_pending = true;
	armed = kicked = done_flag = masked = false;
	rests = writes = hooks = timeouts = 0;
	uint32_t frames_before = frames;
	display_set_brightness(to);
	CHECK(level == to && frames == frames_before && !timeouts);
	CHECK(!armed && !edge_due && !te_enabled && !masked);
	return clock_us - 1000000;
}

static void brightness_cases(void)
{
	powered = esd_on = te_runs = frame_ends = true;
	panel_asleep = idle = false;
	te_misses = 0;
	brightness(100, 255);
	CHECK(writes == 3 && rests && hooks >= rests && brightness_sent());
	CHECK(edge_at == 1000000 - FRAME_US + SCAN_US && written_at - edge_at < 10);

	edge_before_mask = true;
	CHECK(brightness(100, 255) < 10 && !edge_before_mask && writes == 3 && !rests);

	/* With a frame still waiting for its own edge: the edge after that. */
	static const uint32_t picture[1];
	level = 100;
	gamma_sent = s6e63j0x03_get_gamma(level);
	writes = 0;
	push(picture);
	uint32_t frame_edge = te_at;
	display_set_brightness(255);
	CHECK(writes == 3 && edge_at == frame_edge + SCAN_US && written_at - edge_at < 10);

	te_runs = false;
	brightness(100, 255);
	CHECK(writes == 3 && brightness_sent() && !te_misses);
	CHECK(written_at - 1000000 > EDGE_TIMEOUT_US &&
	      written_at - 1000000 < EDGE_TIMEOUT_US + 1100);

	/* No signal to wait for: missed before, or the display not on yet. */
	te_misses = 1;
	CHECK(brightness(100, 255) < 10 && writes == 3 && !rests);
	te_misses = 0;
	esd_on = false;
	CHECK(brightness(100, 255) < 10 && writes == 3 && !rests);
	esd_on = te_runs = true;

	CHECK(brightness(254, 255) < 10 && !writes);
	idle = true;
	CHECK(brightness(100, 255) < 10 && !writes);
	idle = false;
	panel_asleep = true;
	CHECK(brightness(100, 255) < 10 && !writes);
	panel_asleep = false;
	powered = false;
	CHECK(brightness(100, 255) < 10 && !writes);
}

/* A supply that does not come on: no command goes out and the others are off again. */
static void supply_cases(void)
{
	static const unsigned ldos[] = { LDO_MIPI, LDO_VDD3, LDO_VCI };
	armed = kicked = te_enabled = false;
	for (unsigned i = 0; i < ARRAY_SIZE(ldos); i++) {
		failing_ldo = ldos[i];
		writes = 0;
		CHECK(!start() && !writes && !powered && !link && !lcd0);
		CHECK(!(ldos_on & (BIT(LDO_VDD3) | BIT(LDO_VCI))));
	}
	failing_ldo = 0;
	CHECK(start() && writes && powered && lcd0);
	CHECK(ldos_on == (BIT(LDO_MIPI) | BIT(LDO_VDD3) | BIT(LDO_VCI)));
}

static void fails_and_starts_again(void)
{
	CHECK(!powered && !display_is_showing());
	display_flip();
	CHECK(!powered);
	failing_ldo = 0;
	uint32_t frames_before = frames;
	display_flip();
	CHECK(!powered && frames == frames_before);
	clock_us += RESTART_GAP_MS * 1000;
	display_flip();
	frame_wait();
	CHECK(powered && display_is_showing() && frames > frames_before && esd_on);
}

static void retry_cases(void)
{
	stop();
	started = false;
	panel_asleep = true;
	restart_gap = 0;
	failing_ldo = LDO_VDD3;
	CHECK(display_init());
	fails_and_starts_again();

	display_sleep();
	CHECK(!powered);
	restart_gap = 0;
	failing_ldo = LDO_VCI;
	display_wake();
	fails_and_starts_again();
	CHECK(!idle);

	/* The always-on face while it is off: it comes back in idle mode. */
	display_sleep();
	restart_gap = 0;
	failing_ldo = LDO_MIPI;
	display_wake_hidden();
	display_set_idle(true);
	fails_and_starts_again();
	CHECK(idle);
	restart_gap = 0;
	esd = writes_fail = true;
	display_flip();
	CHECK(!powered);
	writes_fail = false;
	fails_and_starts_again();
	CHECK(idle);

	/* Asleep and awake again it starts at once. */
	display_sleep();
	failing_ldo = LDO_MIPI;
	display_wake();
	display_set_idle(true);
	display_sleep();
	failing_ldo = 0;
	display_wake();
	CHECK(display_is_showing() && !idle);
}

int main(void)
{
	display_set_idle_hook(hook);
	te_runs = frame_ends = true;
	tick_ms = 1;

	frame();
	CHECK(!timeouts && clock_us - sent_at <= 1000);
	CHECK(kicked_t - edge_at < 10);
	CHECK(rests <= 20 && spins < 50 && hooks >= rests);
	CHECK(rested_us > (TE_US + FRAME_US) * 9 / 10);

	/* A frame that ends between the check and the masking. */
	ends_before_mask = true;
	frame();
	CHECK(!ends_before_mask && !timeouts && clock_us - sent_at < 10);

	/* The tearing signal and the end of the frame, both between the check and the masking. */
	edge_before_mask = true;
	frame();
	CHECK(!edge_before_mask && !rests && !timeouts && clock_us - sent_at < 10);

	/* No tick soon, or an interrupt that holds the others back. */
	tick_ms = 1000;
	frame();
	CHECK(!rests && !timeouts && clock_us - sent_at < 10);
	tick_ms = 1;
	irq_context = true;
	frame();
	CHECK(!rests && !hooks && timeouts == 1);
	irq_context = false;

	te_runs = false;
	frame();
	CHECK(timeouts == 1 && te_misses == 1);
	CHECK(kicked_t - armed_t > TE_TIMEOUT_US && kicked_t - armed_t < TE_TIMEOUT_US + 1100);
	te_runs = true;

	frame_ends = false;
	frame();
	CHECK(timeouts == 1 && misses == 1);
	CHECK(clock_us - kicked_t > FRAME_TIMEOUT_US &&
	      clock_us - kicked_t < FRAME_TIMEOUT_US + 1100);
	brightness_cases();
	supply_cases();
	retry_cases();
	return failures != 0;
}
