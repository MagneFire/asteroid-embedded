/* Idle through PSCI, the only way the SDA429W's secure world powers a
 * core down. The states, with the shortest sleep each is worth, are the
 * vendor's, but for the system's, which is the RPM collapse's on the other
 * chips. All but that one leave the memory-mapped timer on, so they do not
 * need the display or the other blocks at rest. The system's goes through
 * the RPM, which may stop the crystal: the MPM ends it. */
#include "asteroid.h"
#include "soc/qcom/psci.h"

#define QTMR_CNTACR0   (QTMR_CTL + 0x40)
#define CNTACR_RPCT    BIT(0)
#define CNTACR_RWPT    BIT(5)
#define CNTACR_ALL     0x3f
#define PSCI_EXT_STATE BIT(1)

int cpu_suspend_psci(uint32_t power_state);

static const struct {
	uint32_t power_state, residency_us;
} states[] = {
	[IDLE_CORE] = { 0x40000003, 900 },
	[IDLE_GDHS] = { 0x41000043, 966 },
	[IDLE_CLUSTER] = { 0x41000053, 3116 },
	[IDLE_SYSTEM] = { 0x42000353, 20000 },
};

static bool core_collapsed;

bool psci_idle_init(void)
{
	int version = scm_psci_version();
	int features = version >= 0x10000 ? scm_psci_features(PSCI_CPU_SUSPEND) : -1;
	log_printf("psci: version %08x, CPU_SUSPEND features %d\n", (unsigned)version, features);
	if (features < 0 || !(features & PSCI_EXT_STATE)) {
		log_printf("psci: no extended power states, no power collapse\n");
		return false;
	}
	/* The timer that ends the sleep may be closed to us, which would
	 * only show as a sleep without end. */
	writel(CNTACR_ALL, QTMR_CNTACR0);
	uint32_t access = readl(QTMR_CNTACR0);
	if (~access & (CNTACR_RPCT | CNTACR_RWPT)) {
		log_printf("psci: no access to the wake-up timer (%02lx), no power collapse\n",
			   access);
		return false;
	}
	return true;
}

static uint64_t read_physical_count(void)
{
	uint32_t low, high;
	do {
		high = readl(QTMR_CNTPCT_HI);
		low = readl(QTMR_CNTPCT_LO);
	} while (readl(QTMR_CNTPCT_HI) != high);
	return (uint64_t)high << 32 | low;
}

static bool domain_is_on(uint32_t gdscr)
{
	return readl(gdscr) & MDP_GDSCR_PWR_ON;
}

static bool can_collapse_system(bool cluster)
{
	return cluster && core_collapsed && !domain_is_on(MDP_GDSCR) &&
	       !domain_is_on(GCC_OXILI_CX) && !domain_is_on(GCC_OXILI_GX) &&
	       rpm_can_collapse_system();
}

static enum idle_level select_level(enum idle_level limit, int64_t left)
{
	enum idle_level level = limit;
	while (level > IDLE_WFI &&
	       left < (int64_t)((uint64_t)states[level].residency_us * timer_hz() / 1000000))
		level--;
	return level;
}

int psci_idle(uint64_t deadline, bool cluster, enum idle_level *limit)
{
	int64_t left = (int64_t)(deadline - timer_count());
	enum idle_level level = select_level(*limit, left);
	if (level == IDLE_SYSTEM && !can_collapse_system(cluster))
		level = IDLE_CLUSTER;
	if (level == IDLE_WFI) {
		if (left > 0)
			wfi();
		return IDLE_WFI;
	}
	if (!core_collapsed)
		level = IDLE_CORE;
	/* The deadline is in virtual counts, and the two counters can be
	 * apart. */
	uint64_t wake_t = read_physical_count() + (uint64_t)left;
	writel(0, QTMR_CNTP_CTL);
	writel((uint32_t)wake_t, QTMR_CNTP_CVAL_LO);
	writel((uint32_t)(wake_t >> 32), QTMR_CNTP_CVAL_HI);
	writel(1, QTMR_CNTP_CTL);
	dsb();
	if (level == IDLE_SYSTEM && !mpm_arm(wake_t))
		level = IDLE_CLUSTER;
	uint32_t ppis = gic_cpu_save();
	int result = cpu_suspend_psci(states[level].power_state);
	if (!result) {
		core_collapsed = true;
		gic_cpu_restore(ppis);
		timer_resume();
		return level;
	}
	writel(0, QTMR_CNTP_CTL);
	if (result > 0)
		return -EBUSY;
	log_printf("psci: state %08lx refused (%d), idle back to wfi\n", states[level].power_state,
		   result);
	*limit = IDLE_WFI;
	wfi();
	return -EIO;
}
