/* The SDA429W's side of the idle code on faked registers: its wake-up
 * interrupts, what the MPM is told, and the deepest state by default. */
#include <stdio.h>
#include <string.h>

/* The interrupt masking is not for the host. */
#define __asm__
#define volatile(...)
#include "soc/qcom/spm.c"
#undef volatile
#undef __asm__
#include "check.h"

#define MPM  (0x40000000 + 0x000601d0)
#define IPC  (0x40000000 + 0x0b011008)
#define QTMR (0x40000000 + 0x0b12102c)

static const struct board test_board = { .pmic_mpm = 62, .touch_pins = { .mpm = 27 } };
const struct board *board = &test_board;
uint32_t phys_offset;
volatile unsigned irq_last;
volatile uint32_t park_count[16];
uint32_t park_info[16];

static uint32_t mpm[12], clock_us;
static int stuck_word;
static unsigned interrupts, system_votes, logs, sleeps;
static bool has_psci, sleep_cluster;
static enum idle_level sleep_limit;
static void (*mpm_handler)(void);
static bool timer_attached, mpm_is_edge;

uint32_t readl(uint32_t addr)
{
	CHECK(addr >= MPM && addr < MPM + sizeof mpm);
	return mpm[(addr - MPM) / 4];
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == IPC) {
		CHECK(value == 2);
		interrupts++;
		return;
	}
	if (addr == QTMR) {
		CHECK(!value);
		return;
	}
	/* No SAW is within reach: the secure world runs them. */
	CHECK(addr >= MPM && addr < MPM + sizeof mpm);
	CHECK(!interrupts);
	int word = (int)(addr - MPM) / 4;
	if (word != stuck_word)
		mpm[word] = value;
}

uint32_t time_us(void)
{
	return clock_us++;
}

void delay_us(uint32_t duration_us)
{
	clock_us += duration_us;
}

uint64_t timer_count(void)
{
	return 1000;
}

uint64_t timer_read_deadline(void)
{
	return 1000 + 19200000;
}

uint32_t timer_hz(void)
{
	return 19200000;
}

void timer_resume(void)
{
}

bool sched_has_pending(void)
{
	return false;
}

void irq_attach(unsigned irq_id, void (*handler_fn)(void))
{
	if (irq_id == 40)
		timer_attached = true;
	else if (irq_id == 203)
		mpm_handler = handler_fn;
	else
		CHECK(!"another interrupt");
}

void irq_set_edge(unsigned irq_id)
{
	CHECK(irq_id == 203 && !mpm_handler);
	mpm_is_edge = true;
}

uint32_t gic_cpu_save(void)
{
	return 0;
}

void gic_cpu_restore(uint32_t ppis)
{
}

bool psci_idle_init(void)
{
	return has_psci;
}

int psci_idle(uint64_t deadline, bool cluster, enum idle_level *limit)
{
	sleeps++;
	sleep_cluster = cluster;
	sleep_limit = *limit;
	return IDLE_GDHS;
}

void rpm_system_sleep_votes(void)
{
	system_votes++;
}

int cpu_suspend(uint32_t flag)
{
	CHECK(!"a collapse without PSCI");
	return 1;
}

void secondary_park(void)
{
}

void cpu_entry(void)
{
}

void cpu_resume(void)
{
}

int scm_set_boot_addr(uint32_t phys, uint32_t cpus, bool warm)
{
	CHECK(!"no boot address on this chip");
	return -EIO;
}

void dcache_clean_invalidate_range(const void *addr, uint32_t size)
{
}

void dcache_invalidate_range(const void *addr, uint32_t size)
{
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned len)
{
	return -EIO;
}

uint8_t pmic_read(uint32_t addr)
{
	return 0;
}

bool pmic_is_known(void)
{
	return true;
}

bool pmic_is_pm660(void)
{
	return true;
}

void log_printf(const char *fmt, ...)
{
	(void)fmt;
	logs++;
}

static void test_no_psci(void)
{
	has_psci = false;
	CHECK(!cpu_idle_init() && !timer_attached && !mpm_handler);
	cpu_idle(true);
	CHECK(!sleeps);
	cpu_idle_limit(IDLE_SYSTEM);
	CHECK(!system_votes);
}

static void test_limit(void)
{
	has_psci = true;
	CHECK(cpu_idle_init() && timer_attached && mpm_handler && mpm_is_edge);
	cpu_idle(true);
	CHECK(sleeps == 1 && sleep_cluster && sleep_limit == IDLE_GDHS);
	cpu_idle(false);
	CHECK(sleeps == 2 && !sleep_cluster);
	cpu_idle_limit(IDLE_CLUSTER);
	CHECK(!system_votes);
	cpu_idle_limit(IDLE_SYSTEM);
	cpu_idle(true);
	CHECK(system_votes == 1 && sleep_limit == IDLE_SYSTEM);
}

static void test_arm(void)
{
	memset(mpm, 0xa5, sizeof mpm);
	stuck_word = -1;
	wake_pin_falling(13, true);
	wake_pin_set(11, WAKE_PIN_HIGH);
	CHECK(mpm_arm(0x123456789ull) && interrupts == 1);
	static const uint32_t expected[12] = {
		0x23456789, 0x1,     BIT(27) | BIT(13) | BIT(11),
		BIT(30),    BIT(13), 0,
		0,          0,       BIT(11),
		BIT(30),    0,       0,
	};
	CHECK(!memcmp(mpm, expected, sizeof mpm));

	mpm[10] = BIT(13) | BIT(5);
	mpm_handler();
	CHECK(irq_last == IRQ_LAST_MPM + 13);
	mpm[10] = 0;
	mpm[11] = BIT(30);
	mpm_handler();
	CHECK(irq_last == IRQ_LAST_MPM + 62);

	wake_pin_falling(13, false);
	interrupts = 0;
	CHECK(mpm_arm(0) && !(mpm[2] & BIT(13)) && !mpm[4]);
}

/* A write that does not read back keeps the RPM out of it, but for the
 * wake-up time, which the vendor does not check. */
static void test_not_taken(void)
{
	for (stuck_word = 0; stuck_word < 12; stuck_word++) {
		memset(mpm, 0xa5, sizeof mpm);
		interrupts = 0;
		uint32_t start_us = clock_us;
		bool taken = mpm_arm(1);
		CHECK(taken == (stuck_word < 2) && interrupts == taken);
		CHECK(clock_us - start_us < 200);
	}
	CHECK(logs == 1);
}

int main(void)
{
	chip = &chip_429;
	test_no_psci();
	test_limit();
	test_arm();
	test_not_taken();
	printf("spm_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
