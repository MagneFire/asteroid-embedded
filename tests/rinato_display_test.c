/* rinato's wait for the panel: when the core rests, and that no wakeup or timeout is lost. */
#include <string.h>
#include "check.h"

static void core_rests(void);
#define wfi core_rests
#include "display/display_rinato.c"
#undef wfi

#define TE_US    5000u
#define FRAME_US 11270u

static uint32_t clock_us, tick_ms, te_at, sent_at, rests, spins, hooks, rested_us;
static bool te_runs, frame_ends, masked, irq_context, ends_before_mask, done_flag;
static bool edge_before_mask;

static void interrupts(void)
{
	if (te_runs && armed && !masked && !irq_context && clock_us >= te_at)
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

uint32_t timer_left_ms(void)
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
	if (edge_before_mask && armed) {
		edge_before_mask = false;
		te_irq(TE_PIN);
		done_flag = true;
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
	if (te_runs && armed && te_at < next)
		next = te_at > clock_us ? te_at : clock_us;
	rested_us += next - clock_us;
	clock_us = next;
	rests++;
}

uint32_t readl(uint32_t addr)
{
	if (addr != VIDINTCON1)
		return 0;
	spins++;
	if (frame_ends && kicked && clock_us - kicked_at >= FRAME_US && !done_flag) {
		done_flag = true;
		sent_at = clock_us;
	}
	return done_flag ? INT_I80_PENDING : 0;
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == VIDINTCON1 && value & INT_I80_PENDING)
		done_flag = false;
}

static void hook(void)
{
	hooks++;
}

void dsb(void)
{
}

void dmb(void)
{
}

void gpio_irq_enable(unsigned pin, bool on)
{
}

void gpio_irq_ack(unsigned pin)
{
}

void gpio_irq_config(unsigned pin, unsigned type, void (*fn)(unsigned pin))
{
}

void gpio_set(unsigned pin, unsigned value)
{
}

int regulator_on(unsigned id, uint32_t voltage_uv)
{
	return 0;
}

int regulator_off(unsigned id)
{
	return 0;
}

void dcache_clean_range(const void *addr, uint32_t size)
{
}

uint32_t cmu_mpll_hz(void)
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
	return 0;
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
	armed = kicked = done_flag = masked = false;
	push(picture);
	CHECK(armed);
	frame_wait();
	CHECK(!armed && !kicked && !masked);
}

int main(void)
{
	display_set_idle_hook(hook);
	te_runs = frame_ends = true;
	tick_ms = 1;

	frame();
	CHECK(!timeouts && clock_us - sent_at <= 1000);
	CHECK(kicked_at - te_at < 10);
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
	CHECK(kicked_at - armed_at > TE_TIMEOUT_US && kicked_at - armed_at < TE_TIMEOUT_US + 1100);
	te_runs = true;

	frame_ends = false;
	frame();
	CHECK(timeouts == 1 && misses == 1);
	CHECK(clock_us - kicked_at > FRAME_TIMEOUT_US &&
	      clock_us - kicked_at < FRAME_TIMEOUT_US + 1100);
	return failures != 0;
}
