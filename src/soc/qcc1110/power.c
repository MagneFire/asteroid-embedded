#include "asteroid.h"

#define CLK_OSC       0xa0020000u
#define CLK_SOURCE    0xa0020008u
#define CLK_HOLD      0xa002000cu
#define CLK_SETUP     0xa0020018u
#define REG_SETUP     0xa0040018u
#define DOMAIN_SLEEP  0xa0010038u
#define DOMAIN_STATUS 0xa001003cu
#define FUSE_GATE     0xa0020028u
#define FUSE_CLK      0xa00200e8u
#define FUSE_POWER    0xa0010064u
#define FUSE_DONE     0xa001000cu
#define FUSE_WORD(n)  (0xa0000000u + (n) * 4u)
#define REG_A_ACTIVE  0xa0040304u
#define REG_A_SLEEP   0xa0040308u
#define REG_A_CFG0    0xa004035cu
#define REG_A_CFG1    0xa0040364u
#define REG_B_ACTIVE  0xa0040404u
#define REG_B_SLEEP   0xa0040408u
#define REG_B_CFG0    0xa004045cu
#define REG_B_CFG1    0xa0040464u

#define OSC_SLOW         BIT(1)
#define SOURCE_MASK      0x300u
#define SOURCE_SLEEP     0x101fu
#define SOURCE_SWITCH    BIT(12)
#define HOLD_SLEEP       7u
#define HOLD_CLEAR       0x38u
#define DOMAIN_SLEEP_ALL 8u
#define REQUEST_OFF      2u
#define REQUEST_START    4u
#define REQUEST_RESUME   8u
#define DOMAIN_OFF       1u
#define DOMAIN_ACTIVE    9u
#define DOMAIN_RETAINED  10u
#define FUSE_POWER_DOWN  BIT(20)
#define FUSE_WAIT_US     150
#define REG_ACTIVE       90
#define REG_SLEEP        0x34
#define REG_SLEEP_LOW    0x2c
#define SPINS_MAX        100000
#define PERIPHERALS      (GATE_MASTERS | GATE_SLAVES | GATE_TIMERS)

struct power_domain {
	uint32_t request;
	unsigned shift;
};

static const struct power_domain main_domain = { 0xa0010028u, 0 };
static const struct power_domain unused_domains[] = {
	{ 0xa0010034u, 12 },
	{ 0xa001002cu, 4 },
	{ 0xa0010030u, 8 },
};
static bool ready, failed;
static uint32_t deep_sleeps;

static unsigned read_domain(const struct power_domain *domain)
{
	return readl(DOMAIN_STATUS) >> domain->shift & 0xf;
}

static bool start_domain(const struct power_domain *domain)
{
	unsigned status = read_domain(domain);
	if (status == DOMAIN_RETAINED)
		writel(REQUEST_RESUME, domain->request);
	else if (status == DOMAIN_OFF)
		writel(REQUEST_START, domain->request);
	for (unsigned i = 0; i < SPINS_MAX; i++)
		if (read_domain(domain) == DOMAIN_ACTIVE)
			return true;
	return false;
}

static void stop_domain(const struct power_domain *domain)
{
	if (read_domain(domain) == DOMAIN_RETAINED)
		(void)start_domain(domain);
	if (read_domain(domain) == DOMAIN_ACTIVE)
		writel(REQUEST_OFF, domain->request);
}

static bool are_unused_off(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(unused_domains); i++)
		if (read_domain(&unused_domains[i]) != DOMAIN_OFF)
			return false;
	return true;
}

static int decode_trim(uint32_t fuse)
{
	int trim = (int)(fuse & 0xf);
	return fuse & BIT(4) ? -trim : trim;
}

static void set_regulators(void)
{
	writel(3, FUSE_CLK);
	writel(2, FUSE_GATE);
	writel(readl(FUSE_POWER) & ~FUSE_POWER_DOWN, FUSE_POWER);
	delay_us(FUSE_WAIT_US);
	uint32_t options = readl(FUSE_WORD(1)), trims = readl(FUSE_WORD(7));
	writel(FUSE_POWER_DOWN, FUSE_POWER);
	writel(0, FUSE_GATE);
	writel(0, FUSE_CLK);
	writel(0x1000, FUSE_DONE);

	int trim_a = decode_trim(trims >> 21), trim_b = decode_trim(trims >> 26);
	int sleep_a = trim_a + (options & BIT(27) ? REG_SLEEP_LOW : REG_SLEEP);
	int sleep_b = trim_b + (options & BIT(30) ? REG_SLEEP_LOW : REG_SLEEP);
	writel((uint32_t)(trim_b + REG_ACTIVE), REG_B_ACTIVE);
	writel((uint32_t)(trim_a + REG_ACTIVE), REG_A_ACTIVE);
	writel((uint32_t)sleep_a, REG_A_SLEEP);
	writel((uint32_t)sleep_b, REG_B_SLEEP);
	writel(0x17, REG_A_CFG0);
	writel(0x22, REG_A_CFG1);
	writel(0x17, REG_B_CFG0);
	writel(0x22, REG_B_CFG1);
	log_printf("power: trims %d %d, sleep %d %d\n", trim_a, trim_b, sleep_a, sleep_b);
}

void power_init(void)
{
	log_printf("power: clocks %x %x %x, gates %x, domains %x\n", (unsigned)readl(CLK_OSC),
		   (unsigned)readl(CLK_SOURCE), (unsigned)readl(CLK_HOLD),
		   (unsigned)readl(CLK_GATES), (unsigned)readl(DOMAIN_STATUS));
	writel(readl(CLK_OSC) | OSC_SLOW, CLK_OSC);
	writel(readl(CLK_SOURCE) | SOURCE_SWITCH, CLK_SOURCE);
	writel(readl(CLK_HOLD) & ~HOLD_CLEAR, CLK_HOLD);
	writel(1, CLK_SETUP);
	writel(7, REG_SETUP);
	set_regulators();
	for (unsigned i = 0; i < ARRAY_SIZE(unused_domains); i++)
		stop_domain(&unused_domains[i]);
	ready = true;
}

bool power_can_sleep_deep(void)
{
	return ready && !failed;
}

uint32_t power_get_deep_sleeps(void)
{
	return deep_sleeps;
}

void power_sleep_light(void)
{
	writel(readl(SCB_SCR) & ~SLEEPDEEP, SCB_SCR);
	dsb();
	wfi();
	isb();
}

static void wait_deep(void)
{
	dsb();
	wfi();
#ifdef __arm__
	/* Wait a few cycles before the clock can change. */
	__asm__ volatile("nop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop");
#endif
	isb();
}

static void wait_deep_on_sleep_clock(void)
{
	uint32_t source = readl(CLK_SOURCE), hold = readl(CLK_HOLD);
	if (source & SOURCE_MASK) {
		wait_deep();
		return;
	}
	writel(SOURCE_SLEEP, CLK_SOURCE);
	writel(hold | HOLD_SLEEP, CLK_HOLD);
	wait_deep();
	writel(source, CLK_SOURCE);
	writel(hold, CLK_HOLD);
}

void power_sleep_deep(void)
{
	spi_suspend();
	i2c_suspend();
	uint32_t gates = readl(CLK_GATES);
	writel(gates & ~PERIPHERALS, CLK_GATES);
	stop_domain(&main_domain);
	writel(readl(SCB_SCR) | SLEEPDEEP, SCB_SCR);
	if (are_unused_off()) {
		writel(DOMAIN_SLEEP_ALL, DOMAIN_SLEEP);
		wait_deep_on_sleep_clock();
	} else {
		wait_deep();
	}
	/* An access to the peripherals faults until their domain is back. */
	if (!start_domain(&main_domain))
		failed = true;
	writel(gates, CLK_GATES);
	deep_sleeps++;
}
