/* PSCI idle on a faked secure world and wake-up timer: which state a
 * sleep gets, when the timer and the MPM end it, and what follows a
 * refusal. */
#include <stdio.h>
#include <string.h>

static unsigned waits;

static void count_wait(void)
{
	waits++;
}

#define wfi count_wait
#include "soc/qcom/psci.c"
#undef wfi
#include "check.h"

#define VIRTUAL_NOW 0x123456789ull
#define HZ          19200000u
#define US(us)      ((int64_t)(us) * HZ / 1000000)

static const struct qcom_chip fake_chip = { .gcc = 0x01800000,
					    .qtmr = 0x0b120000,
					    .mdss_clocks = { .gdscr = 0x0184d078 } };
const struct qcom_chip *chip = &fake_chip;

static uint64_t physical_now;
static uint32_t timer_ctl, timer_low, timer_high, access_mask, access_bits;
static bool count_wraps;
static int version, features;
static uint32_t asked_function;
static uint32_t suspend_state;
static int suspend_result;
static unsigned suspends, restores, resumes, logs;
static uint64_t suspend_wake;
static enum idle_level limit;
static bool cluster, mpm_takes;
static uint32_t gdscr, gpu_cx, gpu_gx;
static bool rpm_ready;
static unsigned arms;
static uint64_t mpm_wake;

uint32_t readl(uint32_t addr)
{
	if (addr == 0x0b121004) {
		uint32_t high = (uint32_t)(physical_now >> 32);
		/* The low half runs over between the two reads. */
		if (count_wraps) {
			count_wraps = false;
			physical_now = (uint64_t)(high + 1) << 32 | 5;
		}
		return high;
	}
	if (addr == 0x0b121000)
		return (uint32_t)physical_now;
	if (addr == 0x0184d078)
		return gdscr;
	if (addr == 0x01859044)
		return gpu_cx;
	if (addr == 0x0185901c)
		return gpu_gx;
	CHECK(addr == 0x0b120040);
	return access_bits;
}

void writel(uint32_t value, uint32_t addr)
{
	switch (addr) {
	case 0x0b120040:
		access_bits = value & access_mask;
		break;
	case 0x0b121020:
		CHECK(!(timer_ctl & 1));
		timer_low = value;
		break;
	case 0x0b121024:
		CHECK(!(timer_ctl & 1));
		timer_high = value;
		break;
	case 0x0b12102c:
		timer_ctl = value;
		break;
	default:
		CHECK(!"a register that is not the timer's");
	}
}

uint64_t timer_count(void)
{
	return VIRTUAL_NOW;
}

uint32_t timer_hz(void)
{
	return HZ;
}

int scm_psci_version(void)
{
	return version;
}

int scm_psci_features(uint32_t function)
{
	asked_function = function;
	return features;
}

uint32_t gic_cpu_save(void)
{
	return 0x00100000;
}

void gic_cpu_restore(uint32_t ppis)
{
	CHECK(ppis == 0x00100000);
	restores++;
}

void timer_resume(void)
{
	resumes++;
}

bool rpm_can_collapse_system(void)
{
	return rpm_ready;
}

/* After the timer, which ends the sleep if the MPM does not take it. */
bool mpm_arm(uint64_t wake_t)
{
	CHECK(timer_ctl == 1 && !suspends);
	CHECK(wake_t == ((uint64_t)timer_high << 32 | timer_low));
	arms++;
	mpm_wake = wake_t;
	return mpm_takes;
}

int cpu_suspend_psci(uint32_t power_state)
{
	CHECK(timer_ctl == 1);
	CHECK(power_state != 0x42000353 || (arms == 1 && mpm_takes));
	suspends++;
	suspend_state = power_state;
	suspend_wake = (uint64_t)timer_high << 32 | timer_low;
	return suspend_result;
}

void log_printf(const char *fmt, ...)
{
	(void)fmt;
	logs++;
}

static void reset_counts(void)
{
	suspends = restores = resumes = waits = logs = arms = 0;
	suspend_state = 0;
}

static void test_init(void)
{
	version = 0x10000;
	features = 2;
	access_mask = 0x3f;
	CHECK(psci_idle_init() && asked_function == 0x84000001);
	features = 3;
	CHECK(psci_idle_init());
	/* The original state format, no CPU_SUSPEND, no PSCI 1.0, no PSCI. */
	features = 1;
	CHECK(!psci_idle_init());
	features = -1;
	CHECK(!psci_idle_init());
	features = 2;
	asked_function = 0;
	version = 2;
	CHECK(!psci_idle_init() && !asked_function);
	version = -1;
	CHECK(!psci_idle_init() && !asked_function);
	version = 0x10001;
	CHECK(psci_idle_init());
	/* A timer the secure world keeps. */
	access_mask = 0;
	CHECK(!psci_idle_init());
	access_mask = CNTACR_RPCT;
	CHECK(!psci_idle_init());
	access_mask = CNTACR_RPCT | CNTACR_RWPT;
	CHECK(psci_idle_init());
}

static int idle_for(int64_t left, enum idle_level allowed)
{
	reset_counts();
	limit = allowed;
	return psci_idle(VIRTUAL_NOW + (uint64_t)left, cluster, &limit);
}

static void slept_at(int64_t left, enum idle_level allowed, enum idle_level level,
		     uint32_t power_state, int line)
{
	int result = idle_for(left, allowed);
	bool deep = level != IDLE_WFI;
	if (result != (int)level || suspends != deep || suspend_state != power_state ||
	    waits != !deep || restores != deep || resumes != deep || limit != allowed) {
		printf("%s:%d: slept at %d, state %08x\n", __FILE__, line, result, suspend_state);
		failures++;
	}
}

#define SLEPT(...) slept_at(__VA_ARGS__, __LINE__)

static void allow_system(void)
{
	cluster = mpm_takes = rpm_ready = true;
	/* Off, with the bit that asks for it. */
	gdscr = gpu_cx = gpu_gx = 1;
}

/* Runs before any other sleep: a collapse stays done until the next boot. */
static void test_first_collapse(void)
{
	allow_system();
	/* One that an interrupt kept from happening does not count. */
	suspend_result = 1;
	CHECK(idle_for(HZ, IDLE_GDHS) == -EBUSY && suspend_state == 0x40000003);
	suspend_result = 0;
	SLEPT(US(900) - 1, IDLE_GDHS, IDLE_WFI, 0);
	SLEPT(HZ, IDLE_SYSTEM, IDLE_CORE, 0x40000003);
	CHECK(!arms);
	SLEPT(HZ, IDLE_SYSTEM, IDLE_SYSTEM, 0x42000353);
	SLEPT(HZ, IDLE_GDHS, IDLE_GDHS, 0x41000043);
}

static void test_states(void)
{
	static const int64_t second = HZ;
	suspend_result = 0;
	SLEPT(second, IDLE_WFI, IDLE_WFI, 0);
	SLEPT(second, IDLE_CORE, IDLE_CORE, 0x40000003);
	SLEPT(second, IDLE_GDHS, IDLE_GDHS, 0x41000043);
	SLEPT(second, IDLE_CLUSTER, IDLE_CLUSTER, 0x41000053);

	SLEPT(US(3116), IDLE_CLUSTER, IDLE_CLUSTER, 0x41000053);
	SLEPT(US(3116) - 1, IDLE_CLUSTER, IDLE_GDHS, 0x41000043);
	SLEPT(US(966), IDLE_CLUSTER, IDLE_GDHS, 0x41000043);
	SLEPT(US(966) - 1, IDLE_CLUSTER, IDLE_CORE, 0x40000003);
	SLEPT(US(900), IDLE_CLUSTER, IDLE_CORE, 0x40000003);
	SLEPT(US(900) - 1, IDLE_CLUSTER, IDLE_WFI, 0);
	SLEPT(US(900) - 1, IDLE_CORE, IDLE_WFI, 0);
	/* The longest sleep there is, a day. */
	SLEPT(second * 86400, IDLE_CLUSTER, IDLE_CLUSTER, 0x41000053);
	/* Past already: not even a wait. */
	CHECK(idle_for(-1, IDLE_CLUSTER) == IDLE_WFI && !waits && !suspends);
}

static void test_system(void)
{
	suspend_result = 0;
	allow_system();
	SLEPT(HZ, IDLE_SYSTEM, IDLE_SYSTEM, 0x42000353);
	SLEPT(US(20000), IDLE_SYSTEM, IDLE_SYSTEM, 0x42000353);
	SLEPT(US(20000) - 1, IDLE_SYSTEM, IDLE_CLUSTER, 0x41000053);
	CHECK(!arms);
	/* Only when asked for. */
	SLEPT(HZ, IDLE_CLUSTER, IDLE_CLUSTER, 0x41000053);
	SLEPT(HZ, IDLE_GDHS, IDLE_GDHS, 0x41000043);
	CHECK(!arms);

	cluster = false;
	SLEPT(HZ, IDLE_SYSTEM, IDLE_CLUSTER, 0x41000053);
	SLEPT(US(3116) - 1, IDLE_SYSTEM, IDLE_GDHS, 0x41000043);
	SLEPT(HZ, IDLE_GDHS, IDLE_GDHS, 0x41000043);
	CHECK(!arms);
	allow_system();
	/* A power domain that stays on although it was asked to go off. */
	gdscr = BIT(31) | 1;
	SLEPT(HZ, IDLE_SYSTEM, IDLE_CLUSTER, 0x41000053);
	CHECK(!arms);
	allow_system();
	gpu_cx = BIT(31);
	SLEPT(HZ, IDLE_SYSTEM, IDLE_CLUSTER, 0x41000053);
	CHECK(!arms);
	allow_system();
	gpu_gx = BIT(31);
	SLEPT(HZ, IDLE_SYSTEM, IDLE_CLUSTER, 0x41000053);
	CHECK(!arms);
	allow_system();
	rpm_ready = false;
	SLEPT(HZ, IDLE_SYSTEM, IDLE_CLUSTER, 0x41000053);
	CHECK(!arms);
	allow_system();
	mpm_takes = false;
	SLEPT(HZ, IDLE_SYSTEM, IDLE_CLUSTER, 0x41000053);
	CHECK(arms == 1);

	allow_system();
	physical_now = VIRTUAL_NOW + 0x500000000ull;
	SLEPT(HZ, IDLE_SYSTEM, IDLE_SYSTEM, 0x42000353);
	CHECK(mpm_wake == physical_now + HZ && suspend_wake == mpm_wake);

	suspend_result = 1;
	CHECK(idle_for(HZ, IDLE_SYSTEM) == -EBUSY && limit == IDLE_SYSTEM && !timer_ctl);
	suspend_result = -2;
	CHECK(idle_for(HZ, IDLE_SYSTEM) == -EIO && limit == IDLE_WFI && !timer_ctl);
	suspend_result = 0;
}

/* The sleep is as long in the timer's counts as in the virtual ones. */
static void test_wake(void)
{
	suspend_result = 0;
	physical_now = 1000;
	idle_for(HZ, IDLE_CORE);
	CHECK(suspend_wake == 1000 + HZ);
	physical_now = VIRTUAL_NOW + 0x500000000ull;
	idle_for(HZ, IDLE_CLUSTER);
	CHECK(suspend_wake == physical_now + HZ);
	physical_now = 0x1ffffff00ull;
	idle_for(HZ, IDLE_CORE);
	CHECK(suspend_wake == 0x1ffffff00ull + HZ);
	physical_now = 0x2fffffff0ull;
	count_wraps = true;
	idle_for(HZ, IDLE_CORE);
	CHECK(suspend_wake == 0x300000005ull + HZ);
}

static void test_not_slept(void)
{
	/* An interrupt came first: nothing lost, nothing to restore. */
	suspend_result = 1;
	CHECK(idle_for(HZ, IDLE_GDHS) == -EBUSY);
	CHECK(limit == IDLE_GDHS && !waits && !restores && !resumes && !logs && !timer_ctl);

	/* NOT_SUPPORTED, INVALID_PARAMETERS and DENIED, then INVALID_ADDRESS. */
	static const int errors[] = { -1, -2, -3, -9 };
	for (unsigned i = 0; i < ARRAY_SIZE(errors); i++) {
		suspend_result = errors[i];
		CHECK(idle_for(HZ, IDLE_CLUSTER) == -EIO);
		CHECK(limit == IDLE_WFI && waits == 1 && logs == 1 && !timer_ctl);
		CHECK(!restores && !resumes);
		CHECK(psci_idle(VIRTUAL_NOW + HZ, cluster, &limit) == IDLE_WFI);
		CHECK(suspends == 1 && waits == 2 && logs == 1);
	}
}

int main(void)
{
	test_init();
	test_first_collapse();
	test_states();
	test_system();
	test_wake();
	test_not_slept();
	printf("psci_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
