/* The PMIC driver on faked SPMI registers, with reads that fail on demand.
 * A failed read leaves garbage in the buffer, so that using it shows. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "log.h"

#define irq_attach(irq, handler)             ((void)(handler))
#define gpio_irq_config(gpio, type, handler) ((void)(handler))
#include "soc/qcom/pmic.c"
#include "check.h"

static struct board test_board = {
	.rsense_uohm = 10000,
};
const struct board *board = &test_board;
static struct qcom_chip test_chip;
const struct qcom_chip *chip = &test_chip;
const struct qcom_chip chip_8026;

static uint8_t regs[0x20000];
static uint32_t now_ms = 1000, fail_addr, tick_ms;
static unsigned fail_after;
static int kv_sets;
static struct emmc_info card = { .ready = true };

uint32_t time_ms(void)
{
	return now_ms;
}

uint64_t timer_count(void)
{
	uint32_t now = now_ms;
	now_ms += tick_ms;
	return now / 1000;
}

uint32_t timer_hz(void)
{
	return 1;
}

void delay_us(uint32_t duration_us)
{
	(void)duration_us;
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned len)
{
	bool failed = addr == fail_addr && !(fail_after && fail_after--);
	for (unsigned i = 0; i < len; i++)
		buf[i] = failed ? 0x5b : regs[addr + i];
	return failed ? -EIO : 0;
}

int spmi_write(uint32_t addr, const uint8_t *buf, unsigned len)
{
	memcpy(regs + addr, buf, len);
	return 0;
}

uint8_t pmic_read(uint32_t addr)
{
	uint8_t value = 0;
	return spmi_read(addr, &value, 1) ? 0 : value;
}

void pmic_write(uint32_t addr, uint8_t val)
{
	spmi_write(addr, &val, 1);
}

int spmi_find_apid(uint32_t sid, uint32_t periph)
{
	(void)sid;
	(void)periph;
	return -1;
}

void spmi_irq_enable(int apid)
{
	(void)apid;
}

void spmi_irq_disable(int apid)
{
	(void)apid;
}

uint32_t spmi_read_irq_status(int apid)
{
	(void)apid;
	return 0;
}

void spmi_irq_clear(int apid, uint32_t bits)
{
	(void)apid;
	(void)bits;
}

void sched_irq(void)
{
}

unsigned gpio_get(unsigned gpio)
{
	(void)gpio;
	return 1;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	(void)gpio;
	(void)enabled;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	(void)pin;
	(void)level;
}

const struct emmc_info *emmc_get_card(void)
{
	return &card;
}

int kv_get(const char *key, void *buf, unsigned size)
{
	(void)key;
	(void)buf;
	(void)size;
	return -1;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	(void)key;
	(void)val;
	(void)len;
	kv_sets++;
	return 0;
}

static void set_rtc(uint32_t secs)
{
	for (int i = 0; i < 4; i++)
		regs[RTC_READ + i] = (uint8_t)(secs >> (8 * i));
}

static void test_rtc(void)
{
	uint32_t counter = 1234;
	fail_addr = RTC_READ;
	CHECK(rtc_counter(&counter) == -EIO && counter == 1234);
	CHECK(!rtc_is_valid() && rtc_read() == 0);
	test_chip.rtc_read_only = true;
	rtc_write(1700000000);
	CHECK(!kv_sets && !rtc_offset);

	fail_addr = 0;
	set_rtc(5000);
	CHECK(rtc_is_valid() && rtc_read() == 5000);
	rtc_write(1700000000);
	CHECK(kv_sets == 1 && rtc_read() == 1700000000);
	fail_addr = RTC_READ;
	now_ms += 70000;
	CHECK(rtc_is_valid() && rtc_read() == 1700000070);

	/* The second read, for a low byte of 0, is the one that fails. */
	fail_addr = 0;
	set_rtc(5120);
	CHECK(rtc_read() == 1700000120);
	set_rtc(5376);
	fail_addr = RTC_READ;
	fail_after = 1;
	CHECK(rtc_read() == 1700000120);
	fail_after = 0;

	test_chip.rtc_read_only = false;
	rtc_offset = 0;
	regs[RTC_CTRL] = RTC_ENABLE | 1;
	fail_addr = RTC_CTRL;
	rtc_write(6000);
	CHECK(regs[RTC_CTRL] == (RTC_ENABLE | 1) && !regs[RTC_WRITE] && !regs[RTC_WRITE + 1]);
	fail_addr = RTC_READ;
	rtc_write(6000);
	CHECK(regs[RTC_WRITE] == (6000 & 0xff) && regs[RTC_CTRL] == (RTC_ENABLE | 1));
	CHECK(rtc_read() == 6000);
	fail_addr = 0;
}

static void test_rtc_second_boundary(void)
{
	uint32_t counter;
	set_rtc(5001);
	tick_ms = 1000;
	CHECK(!rtc_counter(&counter) && counter == 5001);
	tick_ms = 0;
}

int main(void)
{
	test_rtc();
	test_rtc_second_boundary();
	if (!failures)
		printf("pmic: ok\n");
	return failures ? 1 : 0;
}
