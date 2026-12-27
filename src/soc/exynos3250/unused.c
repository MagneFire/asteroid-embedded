#include <string.h>
#include "asteroid.h"

#define CMU(r) (CMU_BASE + (r))
#define PMU(r) (PMU_BASE + (r))

#define CORE1_CONFIG    PMU(0x2080u)
#define CORE1_STATUS    PMU(0x2084u)
#define CORE1_PWR       3u
#define CORE1_AUTO_WAKE BIT(31)
#define ISP_ARM_OPTION  PMU(0x2288u)
#define PD_CONFIG(pd)   PMU(pd)
#define PD_STATUS(pd)   PMU((pd) + 4u)
#define PD_OPTION(pd)   PMU((pd) + 8u)
#define PD_ON           7u
#define PD_SC_FEEDBACK  2u
#define PD_US           5000u
#define PD_ISP_US       70000u
#define CORE_US         5000u

#define PD_CAM 0x3c00u
#define PD_MFC 0x3c40u
#define PD_G3D 0x3c60u
#define PD_ISP 0x3ca0u

struct reg_bits {
	uint32_t reg, bits;
};

/* A domain only goes off with its clocks running. */
static const struct domain {
	const char *name;
	uint32_t pmu_reg, timeout_us;
	struct reg_bits clocks[5];
	uint16_t sys_pwr[4];
} domains[] = {
	/* The camera's domain only follows the image signal processor's. */
	{ "isp",
	  PD_ISP,
	  PD_ISP_US,
	  { { CMU(0xc338u), 0x1110u }, { CMU(0xc838u), 0x1eu } },
	  { 0x1154u, 0x13b8u, 0x1174u, 0x1050u } },
	{ "cam",
	  PD_CAM,
	  PD_US,
	  { { CMU(0xc320u), 0x00100001u },
	    { CMU(0xc720u), 0x6bdcdd77u },
	    { CMU(0xc738u), 0x3c07u },
	    { CMU(0xc820u), 0x100u },
	    { CMU(0xc920u), 0x000f7bc7u } },
	  { 0x1140u, 0x1160u } },
	{ "mfc",
	  PD_MFC,
	  PD_US,
	  { { CMU(0xc728u), 0x000b8036u }, { CMU(0xc928u), 0x2bu } },
	  { 0x1148u, 0x1168u } },
	{ "g3d",
	  PD_G3D,
	  PD_US,
	  { { CMU(0xc72cu), 0x00050038u }, { CMU(0xc92cu), 0xfu } },
	  { 0x114cu, 0x116cu } },
};

static const struct reg_bits gates[] = {
	{ CMU(0xc820u), BIT(8) | BIT(2) | BIT(1) | BIT(0) },
	{ CMU(0xc828u), BIT(0) },
	{ CMU(0xc82cu), BIT(0) },
	/* ADC, external bus, MMC2 and MMC1 */
	{ CMU(0xc840u), BIT(9) | BIT(6) | BIT(2) | BIT(1) },
	/* I2S, PCM, SPI1, UART2 and UART1 */
	{ CMU(0xc850u), BIT(18) | BIT(16) | BIT(7) | BIT(2) | BIT(1) },
	{ CMU(0xc920u), 0x000f7bc7u },
	{ CMU(0xc928u), 0x2bu },
	{ CMU(0xc92cu), 0xfu },
	/* ADC, USB host, external bus, SDMMC2, SDMMC1 and both DMA controllers */
	{ CMU_GATE_IP_FSYS, BIT(20) | BIT(12) | BIT(11) | BIT(7) | BIT(6) | BIT(1) | BIT(0) },
	{ CMU_GATE_IP_PERIL, BIT(24) | BIT(23) | BIT(21) | GATE_SPI(1) | GATE_I2C(3) | GATE_I2C(4) |
				     GATE_I2C(5) | GATE_I2C(6) | GATE_I2C(7) | GATE_UART(2) |
				     GATE_UART(1) },
};

static uint32_t found_gates[ARRAY_SIZE(gates)], found_domains;
static bool off;

static bool wait_status(uint32_t reg, uint32_t mask, uint32_t want, uint32_t us)
{
	uint32_t t0 = time_us();
	while ((readl(reg) & mask) != want)
		if (time_us() - t0 > us)
			return false;
	return true;
}

static void rmw(uint32_t reg, uint32_t clr, uint32_t set)
{
	uint32_t flags = irq_save();
	writel((readl(reg) & ~clr) | set, reg);
	irq_restore(flags);
}

static bool core1_is_off(void)
{
	return !(readl(CORE1_STATUS) & CORE1_PWR);
}

/* The core only goes off once it waits for an interrupt. */
void core1_stop(void)
{
	uint32_t st = readl(CORE1_STATUS), conf = readl(CORE1_CONFIG);
	if (st & CORE1_PWR) {
		writel(conf & ~CORE1_PWR, CORE1_CONFIG);
		if (!wait_status(CORE1_STATUS, CORE1_PWR, 0, CORE_US))
			writel(conf, CORE1_CONFIG);
	}
	static bool said;
	if (!said || !core1_is_off())
		log_printf("power: core 1 config %lx status %lx, %s\n", conf, st,
			   !(st & CORE1_PWR) ? "was off" :
			   core1_is_off()    ? "now off" :
					       "stays on");
	said = true;
}

/* The PMU only goes into the sleep with both cores powered. */
bool core1_start(void)
{
	writel(readl(CORE1_CONFIG) | CORE1_PWR | CORE1_AUTO_WAKE, CORE1_CONFIG);
	return wait_status(CORE1_STATUS, CORE1_PWR, CORE1_PWR, CORE_US);
}

static bool domain_set(const struct domain *d, bool on)
{
	for (unsigned i = 0; i < ARRAY_SIZE(d->clocks) && d->clocks[i].reg; i++)
		rmw(d->clocks[i].reg, 0, d->clocks[i].bits);
	for (unsigned i = 0; i < ARRAY_SIZE(d->sys_pwr) && d->sys_pwr[i]; i++)
		writel(0, PMU(d->sys_pwr[i]));
	writel(PD_SC_FEEDBACK, PD_OPTION(d->pmu_reg));
	uint32_t want = on ? PD_ON : 0;
	writel(want, PD_CONFIG(d->pmu_reg));
	if (wait_status(PD_STATUS(d->pmu_reg), PD_ON, want, d->timeout_us))
		return true;
	if (d->pmu_reg == PD_ISP && !on) {
		writel(0, ISP_ARM_OPTION);
		if (wait_status(PD_STATUS(d->pmu_reg), PD_ON, want, PD_US))
			return true;
	}
	log_printf("power: %s domain stays at %lx\n", d->name,
		   readl(PD_STATUS(d->pmu_reg)) & PD_ON);
	return false;
}

static uint32_t domains_read_active(void)
{
	uint32_t on = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(domains); i++)
		if (readl(PD_STATUS(domains[i].pmu_reg)) & PD_ON)
			on |= BIT(i);
	return on;
}

static uint32_t clocked_off(void)
{
	uint32_t active = domains_read_active();
	for (unsigned i = 0; i < ARRAY_SIZE(domains); i++)
		if ((active & BIT(i)) && !domain_set(&domains[i], false))
			domain_set(&domains[i], true);
	uint32_t left = domains_read_active();
	for (unsigned i = 0; i < ARRAY_SIZE(gates); i++) {
		/* A domain that did not go off keeps its clocks. */
		bool domain = gates[i].reg < CMU(0xc840u) ||
			      (gates[i].reg >= CMU(0xc920u) && gates[i].reg < CMU_GATE_IP_FSYS);
		if (!domain || !left)
			rmw(gates[i].reg, gates[i].bits, 0);
	}
	return left;
}

void unused_resume(void)
{
	if (off)
		clocked_off();
}

static void all_off(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(gates); i++)
		found_gates[i] = readl(gates[i].reg) & gates[i].bits;
	found_domains = domains_read_active();
	uint32_t left = clocked_off();
	off = true;
	log_printf(
		"power: domains %lx -> %lx (isp cam mfc g3d), fsys gates %08lx, peril gates %08lx\n",
		found_domains, left, readl(CMU_GATE_IP_FSYS), readl(CMU_GATE_IP_PERIL));
}

static void all_back(void)
{
	for (unsigned i = ARRAY_SIZE(domains); i-- > 0;)
		if (found_domains & BIT(i))
			domain_set(&domains[i], true);
	for (unsigned i = 0; i < ARRAY_SIZE(gates); i++)
		rmw(gates[i].reg, gates[i].bits, found_gates[i]);
	off = false;
}

void unused_init(void)
{
	core1_stop();
	all_off();
}

void unused_command(const char *args, say_fn say)
{
	if (!strcmp(args, "on") && off)
		all_back();
	else if (!strcmp(args, "off") && !off)
		all_off();
	say("unused blocks %s, core 1 %s, domains on %lx, fsys gates %08lx, peril gates %08lx\n",
	    off ? "off" : "as found", core1_is_off() ? "off" : "on", domains_read_active(),
	    readl(CMU_GATE_IP_FSYS), readl(CMU_GATE_IP_PERIL));
}
