#include <string.h>
#include "check.h"
#include "soc/exynos3250/s2mps14.c"

#define START_SECS 1797695850u

static const struct board test_board;
const struct board *board = &test_board;

static uint8_t pmic_regs[0x100], rtc_regs[0x20];
static uint64_t pmic_ms;
static uint32_t timer_ms;

static void run(uint32_t elapsed_ms)
{
	pmic_ms += elapsed_ms;
	timer_ms += elapsed_ms;
}

static uint32_t pmic_secs(void)
{
	return START_SECS + (uint32_t)(pmic_ms / 1000);
}

uint32_t time_ms(void)
{
	return timer_ms;
}

void delay_ms(uint32_t ms)
{
	run(ms);
}

void timer_advance(uint32_t elapsed_ms)
{
	timer_ms += elapsed_ms;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	     uint8_t *read_buf, unsigned read_len)
{
	uint8_t *regs = addr == RTC_ADDR ? rtc_regs : pmic_regs;
	if (write_len > 1)
		memcpy(regs + write_buf[0], write_buf + 1, write_len - 1);
	if (addr == RTC_ADDR && write_len > 1 && write_buf[0] == RTC_UPDATE) {
		if (regs[RTC_UPDATE] & RTC_RUDR)
			s2mps14_rtc_encode(pmic_secs(), regs + RTC_SEC);
		regs[RTC_UPDATE] = 0;
	}
	if (read_len)
		memcpy(read_buf, regs + write_buf[0], read_len);
	return 0;
}

unsigned gpio_get(unsigned gpio)
{
	return 1;
}

void gpio_irq_config(unsigned gpio, unsigned type, void (*fn)(unsigned gpio))
{
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
}

void sched_irq(void)
{
}

int max77836_ldo(unsigned ldo, bool on, uint32_t voltage_uv)
{
	return 0;
}

static void check_rtc(uint32_t slept_s, uint32_t awake_s)
{
	int32_t ahead = (int32_t)(rtc_read() - pmic_secs());
	CHECKF(ahead >= -1 && ahead <= 1, "%u s after a sleep of %u s: %d s ahead", awake_s,
	       slept_s, ahead);
}

static void sleep_for(struct sleep_clock *anchor, uint32_t slept_s)
{
	uint32_t now, before_ms = timer_ms;
	CHECK(s2mps14_set_alarm(slept_s, &now));
	sleep_anchor(anchor, now, time_ms());
	pmic_ms += slept_s * 1000;
	CHECK(s2mps14_set_alarm(0, NULL));
	rtc_catch_up(anchor);
	uint32_t counted_ms = timer_ms - before_ms;
	CHECK(counted_ms > (slept_s - 1) * 1000 && counted_ms < (slept_s + 1) * 1000);
}

int main(void)
{
	static const uint32_t sleeps_s[] = { 10, 34, 59, 120 };
	struct sleep_clock anchor = { 0 };
	rtc_regs[RTC_CTRL] = S2MPS14_RTC_CTRL_MODEL24;
	CHECK(s2mps14_init(0));
	for (unsigned i = 0; i < ARRAY_SIZE(sleeps_s); i++) {
		run(12345);
		sleep_for(&anchor, sleeps_s[i]);
		for (uint32_t awake_s = 0; awake_s <= 2 * RTC_REREAD_MS / 1000; awake_s++) {
			check_rtc(sleeps_s[i], awake_s);
			run(1000);
		}
	}
	/* Woken again before the reading is taken anew. */
	for (unsigned i = 0; i < 5; i++) {
		sleep_for(&anchor, 34);
		check_rtc(34, 0);
		run(1700);
	}
	if (failures)
		printf("s2mps14_test: %d failures\n", failures);
	return failures != 0;
}
