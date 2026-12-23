/* Idle, and the deeper `idle core` (AFTR) and `idle cluster` (system sleep). */
#include "asteroid.h"
#include "idle_block.h"
#include "sched.h"
#include "storage/emmc.h"

#define CMU(offset) (CMU_BASE + (offset))
#define PMU(offset) (PMU_BASE + (offset))

#define SEQ_CONFIG         PMU(0x200u)
#define SEQ_OPTION         PMU(0x208u)
#define SEQ_CONFIG_COREBLK PMU(0x240u)
#define SEQ_LOWPWR         BIT(16) /* clear to arm, set by the way through */
#define SEQ_WFI_ALL        0x1b1b0000u
#define WAKEUP_STAT        PMU(0x600u)
#define WAKEUP_MASK        PMU(0x608u)
#define WAKEUP_STAT2       PMU(0x610u)
#define WAKEUP_MASK2       PMU(0x614u)
#define AFTR_WAKEUP_MASK   0x40003ffeu /* the GIC's interrupts only */
#define AFTR_EINT_MASK     BIT(6)      /* the panel's tearing signal */
#define SLEEP_WAKEUP_MASK  0x7fffffffu /* the gpx pins only */
#define COMMON_OPTION      PMU(0x2408u)
#define SKIP_ACE_ACP       BIT(7)
#define L2_OPTION          PMU(0x2608u)
#define L2_RETENTION       BIT(4)
#define OPTION_SC_COUNTER  BIT(0)
#define OPTION_SC_FEEDBACK BIT(1)
#define PAD_RELEASE        BIT(28)
#define PD_STATUS(domain)  PMU((domain) + 4u)

#define PWR_CTRL1            CMU(0x15020u)
#define PWR_CTRL2            CMU(0x15024u)
#define PWR_CTRL1_CLOCK_DOWN (3u << 8)
#define PWR_CTRL1_RATIOS     (7u << 28 | 7u << 16)
#define PWR_CTRL1_IDLE_ALL   0x3ffu
#define PWR_CTRL2_CLOCK_UP   (3u << 24)
#define PWR_CTRL2_STEPS      (0xffffu << 8 | 0x77u)
#define PWR_CTRL2_STOCK      (100u << 16 | 10u << 8 | 1u << 4)
#define SRC_ACP              0x10450300u
#define SRC_MASK_ACP         0x10450304u
#define EPLL_CON0            0x105c1114u
#define VPLL_CON0            CMU(0xc120u)
#define PLL_ON               BIT(31)
#define PLL_LOCKED           BIT(29)

#define GICC_HPPIR (GICC_BASE + 0x18u)

#define SYSRAM(offset)   (SYSRAM_NS + (offset))
#define SYSRAM_SLEEP_PC  0x08u
#define SYSRAM_AFTR_PC   0x24u
#define SYSRAM_CPU0_MODE 0x28u
#define CPU_MODE_MASK    0x1fu
#define CPU_MODE_C2      BIT(3)
#define SLEEP_MAGIC      0x00000badu
#define AFTR_MAGIC       0xfcba0d10u

#define SMC_REG         (-101)
#define SMC_SFR_WRITE   0x40000000u
#define SYSRAM_CPU1_PEN 0x02020004u

extern char resume_entry[];
int core_power_down(bool sleep);
uint32_t secure_call(int cmd, uint32_t arg1, uint32_t arg2, uint32_t arg3);

struct pmu_conf {
	uint16_t reg;
	uint8_t aftr, sleep;
};

static const struct pmu_conf pmu_table[] = {
	{ 0x1000, 0, 2 }, { 0x1004, 0, 0 }, { 0x1008, 0, 0 }, { 0x1010, 0, 2 }, { 0x1014, 0, 0 },
	{ 0x1018, 0, 0 }, { 0x1050, 1, 0 }, { 0x1054, 0, 0 }, { 0x1058, 0, 0 }, { 0x1080, 0, 2 },
	{ 0x10c0, 0, 3 }, { 0x1100, 1, 0 }, { 0x1104, 1, 0 }, { 0x110c, 1, 0 }, { 0x13b0, 1, 1 },
	{ 0x13b4, 1, 1 }, { 0x13c0, 1, 1 }, { 0x1110, 1, 0 }, { 0x1114, 1, 0 }, { 0x111c, 1, 0 },
	{ 0x1120, 1, 0 }, { 0x1124, 1, 0 }, { 0x13c4, 1, 0 }, { 0x1128, 1, 0 }, { 0x112c, 1, 0 },
	{ 0x13c8, 1, 1 }, { 0x1138, 1, 0 }, { 0x1130, 1, 0 }, { 0x1134, 1, 0 }, { 0x1140, 1, 0 },
	{ 0x1148, 1, 0 }, { 0x114c, 1, 0 }, { 0x1150, 1, 0 }, { 0x1154, 1, 0 }, { 0x1158, 1, 0 },
	{ 0x1160, 1, 0 }, { 0x1168, 1, 0 }, { 0x116c, 1, 0 }, { 0x1170, 1, 0 }, { 0x1174, 1, 0 },
	{ 0x1178, 1, 0 }, { 0x1180, 3, 0 }, { 0x1184, 1, 1 }, { 0x1188, 3, 3 }, { 0x1190, 3, 0 },
	{ 0x1194, 1, 1 }, { 0x1198, 3, 3 }, { 0x11a0, 1, 0 }, { 0x11a4, 1, 1 }, { 0x11b0, 1, 0 },
	{ 0x11b4, 1, 1 }, { 0x1200, 1, 0 }, { 0x1204, 1, 0 }, { 0x1220, 1, 0 }, { 0x1224, 1, 0 },
	{ 0x1228, 1, 0 }, { 0x122c, 1, 0 }, { 0x1218, 1, 0 }, { 0x1208, 1, 0 }, { 0x1230, 1, 0 },
	{ 0x1234, 1, 0 }, { 0x1238, 1, 0 }, { 0x1240, 1, 0 }, { 0x1260, 1, 0 }, { 0x1280, 1, 0 },
	{ 0x1284, 1, 0 }, { 0x12c0, 1, 0 }, { 0x12c4, 1, 0 }, { 0x1300, 1, 0 }, { 0x1340, 1, 0 },
	{ 0x1344, 1, 0 }, { 0x1348, 1, 0 }, { 0x1350, 1, 0 }, { 0x1354, 1, 0 }, { 0x1380, 7, 0 },
	{ 0x1388, 7, 0 }, { 0x138c, 7, 0 }, { 0x1390, 7, 0 }, { 0x1394, 7, 0 }, { 0x1398, 7, 0 },
	{ 0x13b8, 1, 0 },
};

static const uint16_t pmu_options[] = { 0x2008, 0x2088, 0x2408, 0x2c48, 0x2ca8,
					0x3c08, 0x3c48, 0x3c68, 0x3c88, 0x3ca8 };

/* Crystal and supply settling times for the way back. */
static const uint32_t pmu_times[][2] = { { 0x341c, 0xbb8 },
					 { 0x343c, 0xbb8 },
					 { 0x361c, 0x1d4c },
					 { 0x363c, 0x1d4c } };

static const uint16_t pad_groups[] = { 0x3028, 0x3108, 0x3128, 0x3148, 0x3168,
				       0x3188, 0x31a8, 0x30c8, 0x31c8 };

/* In the order they are put back; the processor's and the memory's are S-Boot's. */
static const uint32_t cmu_regs[] = {
	CMU(0xc210), CMU(0xc214), CMU(0xc220), CMU(0xc228), CMU(0xc22c), CMU(0xc234), CMU(0xc238),
	CMU(0xc240), CMU(0xc250), CMU(0xc254), SRC_ACP,     0x105c1120,  CMU(0x4500), CMU(0x8500),
	CMU(0xc510), CMU(0xc520), CMU(0xc528), CMU(0xc52c), CMU(0xc534), CMU(0xc538), CMU(0xc540),
	CMU(0xc544), CMU(0xc548), CMU(0xc550), CMU(0xc554), CMU(0xc558), CMU(0xc55c), CMU(0xc560),
	CMU(0xc564), CMU(0xc568), CMU(0xc580), CMU(0x4800), CMU(0x8800), CMU(0x8960), CMU(0xc920),
	CMU(0xc928), CMU(0xc92c), CMU(0xc934), CMU(0xc938), CMU(0xc940), CMU(0xc950), CMU(0xc970),
	0x10450900,  0x10450904,  CMU(0xc820), CMU(0xc828), CMU(0xc82c), CMU(0xc834), CMU(0xc838),
	CMU(0xc840), CMU(0xc850), CMU(0xc334), CMU(0xc340), CMU(0xc350), CMU(0xc354), CMU(0xc310),
	CMU(0xc320), CMU(0xc338), 0x105c1110,  0x105c1114,  0x105c1118,  CMU(0xc020), CMU(0xc120),
	CMU(0xc124),
};

static const uint32_t cmu_sboot[] = { CMU(0x14200), CMU(0x14900), 0x105c0300, 0x105c0900,
				      0x105c0904 };

/* The sources the sequencer needs open. */
static const uint32_t sleep_masks[][2] = {
	{ CMU(0xc310), 0x00000001 }, { CMU(0xc320), 0xd1100001 }, { CMU(0xc334), 0x00001001 },
	{ CMU(0xc338), 0x00001111 }, { CMU(0xc340), 0x10000111 }, { CMU(0xc350), 0x00011111 },
	{ CMU(0xc354), 0x00110011 }, { SRC_MASK_ACP, 0x00010000 }
};

static uint32_t cmu_kept[ARRAY_SIZE(cmu_regs)], sboot_kept[ARRAY_SIZE(cmu_sboot)], acp_mask_kept;

static enum idle_level limit = IDLE_WFI;
static bool clock_down_cleared;
static uint32_t blocked_by, last_stat, last_stat2;
static struct sleep_clock rtc_clock;

static struct {
	uint32_t entries, failed;
	uint64_t counts;
} aftr, asleep;

static uint64_t line_aftr, line_asleep, line_t;

static void rmw(uint32_t reg, uint32_t clr, uint32_t set)
{
	writel((readl(reg) & ~clr) | set, reg);
}

static bool irq_waiting(void)
{
	return (readl(GICC_HPPIR) & 0x3ffu) < 1020;
}

static uint32_t blocked(bool sleep)
{
	struct idle_state state = {
		.core1 = readl(PMU(0x2084u)),
		.lcd0 = readl(PD_STATUS(0x3c80u)),
		.cam = readl(PD_STATUS(0x3c00u)),
		.mfc = readl(PD_STATUS(0x3c40u)),
		.g3d = readl(PD_STATUS(0x3c60u)),
		.isp = readl(PD_STATUS(0x3ca0u)),
		.gate_fsys = readl(CMU_GATE_IP_FSYS),
		.gate_peril = readl(CMU_GATE_IP_PERIL),
		.uart_busy = !uart_idle(0),
	};
	if (sleep) {
		state.cable = batt_cable();
		state.pmic = s2mps14_present();
		state.next_ms = timer_left_ms();
	}
	return idle_blocked(&state, sleep);
}

static void clock_down_set(bool on)
{
	uint32_t idle = on ? PWR_CTRL1_IDLE_ALL : PWR_CTRL1_IDLE_ALL & ~PWR_CTRL1_CLOCK_DOWN;
	rmw(PWR_CTRL1, PWR_CTRL1_RATIOS | PWR_CTRL1_IDLE_ALL, PWR_CTRL1_RATIOS | idle);
	rmw(PWR_CTRL2, PWR_CTRL2_STEPS | PWR_CTRL2_CLOCK_UP,
	    PWR_CTRL2_STOCK | (on ? PWR_CTRL2_CLOCK_UP : 0));
	clock_down_cleared = !on;
}

bool cpu_idle_init(void)
{
	clock_down_set(true);
	line_t = timer_count();
	return true;
}

static void pmu_setup(bool sleep)
{
	clock_down_set(false);
	for (unsigned i = 0; i < ARRAY_SIZE(pmu_table); i++)
		writel(sleep ? pmu_table[i].sleep : pmu_table[i].aftr, PMU(pmu_table[i].reg));
	for (unsigned i = 0; i < ARRAY_SIZE(pmu_options); i++)
		rmw(PMU(pmu_options[i]), OPTION_SC_COUNTER, OPTION_SC_FEEDBACK);
	rmw(COMMON_OPTION, 0, SKIP_ACE_ACP);
	writel(SEQ_WFI_ALL, SEQ_OPTION);
	if (!sleep)
		return;
	rmw(L2_OPTION, L2_RETENTION, 0);
	for (unsigned i = 0; i < ARRAY_SIZE(pmu_times); i++)
		writel(pmu_times[i][1], PMU(pmu_times[i][0]));
}

/* Still armed means the sequencer never ran. */
static bool seq_done(uint32_t reg)
{
	bool done = readl(reg) & SEQ_LOWPWR;
	rmw(reg, 0, SEQ_LOWPWR);
	return done;
}

static bool aftr_enter(void)
{
	if (irq_waiting())
		return false;
	uint32_t most = wdt_guard_ms() / 4 * 3;
	if (timer_left_ms() > most)
		timer_next(most);
	bool armed = wdt_armed();
	uint64_t start = timer_count();
	boot_stage(BOOT_STAGE("aftr"));
	wdt_guard();
	uint32_t eint_mask = readl(PMU_EINT_WAKEUP_MASK), mode = readl(SYSRAM(SYSRAM_CPU0_MODE));
	writel(AFTR_WAKEUP_MASK, WAKEUP_MASK);
	writel(0, WAKEUP_MASK2);
	writel(AFTR_EINT_MASK, PMU_EINT_WAKEUP_MASK);
	pmu_setup(false);
	writel((uint32_t)(uintptr_t)resume_entry, SYSRAM(SYSRAM_AFTR_PC));
	writel(AFTR_MAGIC, SYSRAM(SYSRAM_AFTR_FLAG));
	writel((mode & ~CPU_MODE_MASK) | CPU_MODE_C2, SYSRAM(SYSRAM_CPU0_MODE));
	uint32_t ppis = gic_cpu_save();
	rmw(SEQ_CONFIG, SEQ_LOWPWR, 0);
	dsb();

	bool lost = !core_power_down(false);

	bool done = seq_done(SEQ_CONFIG) && lost;
	if (lost)
		gic_cpu_restore(ppis);
	writel(0, SYSRAM(SYSRAM_AFTR_FLAG));
	writel(mode & ~CPU_MODE_C2, SYSRAM(SYSRAM_CPU0_MODE));
	last_stat = readl(WAKEUP_STAT);
	last_stat2 = readl(WAKEUP_STAT2);
	writel(0, WAKEUP_STAT);
	writel(eint_mask, PMU_EINT_WAKEUP_MASK);
	wdt_unguard(armed);
	boot_stage(BOOT_STAGE("up  "));
	uint64_t spent = timer_count() - start;
	if (done) {
		aftr.entries++;
		aftr.counts += spent;
	} else if (!aftr.failed++) {
		log_printf("idle: aftr refused, wakeup %08lx %08lx\n", last_stat, last_stat2);
	}
	return done;
}

static void cmu_save(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(cmu_regs); i++)
		cmu_kept[i] = readl(cmu_regs[i]);
	for (unsigned i = 0; i < ARRAY_SIZE(cmu_sboot); i++)
		sboot_kept[i] = readl(cmu_sboot[i]);
	acp_mask_kept = readl(SRC_MASK_ACP);
}

static void pll_wait(uint32_t con)
{
	uint32_t start = time_us();
	if (!(readl(con) & PLL_ON))
		return;
	while (!(readl(con) & PLL_LOCKED))
		if (time_us() - start > 2000) {
			log_printf("idle: pll %08lx not locked\n", con);
			return;
		}
}

static void cmu_restore(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(cmu_regs); i++)
		writel(cmu_kept[i], cmu_regs[i]);
	writel(acp_mask_kept, SRC_MASK_ACP);
	pll_wait(EPLL_CON0);
	pll_wait(VPLL_CON0);
}

static void sboot_check(void)
{
	static bool said;
	for (unsigned i = 0; i < ARRAY_SIZE(cmu_sboot) && !said; i++)
		if (readl(cmu_sboot[i]) != sboot_kept[i]) {
			said = true;
			log_printf("idle: clock register %08lx came back as %08lx, was %08lx\n",
				   cmu_sboot[i], readl(cmu_sboot[i]), sboot_kept[i]);
		}
}

static void chip_restore(uint64_t count)
{
	timer_restart(count);
	writel(SEQ_WFI_ALL, SEQ_OPTION);
	cmu_restore();
	gpio_sleep_restore();
	for (unsigned i = 0; i < ARRAY_SIZE(pad_groups); i++)
		writel(PAD_RELEASE, PMU(pad_groups[i]));
	if (!last_stat)
		gpio_wake_clear();
	gic_restore();
	i2c_resume();
	spi_resume();
	uart_resume();
}

static bool sleep_through(uint64_t start)
{
	uint32_t inform2 = readl(PMU_INFORM(2)), inform3 = readl(PMU_INFORM(3));
	cmu_save();
	gpio_sleep_save();
	gic_save();
	boot_stage(BOOT_STAGE("slep"));
	wdt_guard();
	writel(SLEEP_WAKEUP_MASK, WAKEUP_MASK);
	writel(gpio_wake_mask(), PMU_EINT_WAKEUP_MASK);
	writel(0, WAKEUP_STAT);
	pmu_setup(true);
	writel((uint32_t)(uintptr_t)resume_entry, SYSRAM(SYSRAM_SLEEP_PC));
	writel(SLEEP_MAGIC, SYSRAM(SYSRAM_SLEEP_FLAG));
	for (unsigned i = 0; i < ARRAY_SIZE(sleep_masks); i++)
		writel(sleep_masks[i][1], sleep_masks[i][0]);
	rmw(SRC_ACP, 0xfu << 16, 1u << 16);
	rmw(SEQ_CONFIG, SEQ_LOWPWR, 0);
	rmw(SEQ_CONFIG_COREBLK, SEQ_LOWPWR, 0);
	secure_call(SMC_REG, SMC_SFR_WRITE | SYSRAM_CPU1_PEN >> 2, 0, 0);

	bool lost = core1_start();
	if (lost) {
		wdt_sleep();
		lost = !core_power_down(true);
	}

	last_stat = readl(WAKEUP_STAT);
	last_stat2 = readl(WAKEUP_STAT2);
	writel(0, SYSRAM(SYSRAM_SLEEP_FLAG));
	bool done = seq_done(SEQ_CONFIG) && lost;
	seq_done(SEQ_CONFIG_COREBLK);
	if (lost)
		chip_restore(start);
	else
		cmu_restore();
	writel(inform2, PMU_INFORM(2));
	writel(inform3, PMU_INFORM(3));
	writel(0, WAKEUP_STAT);
	core1_stop();
	return done;
}

static bool sleep_enter(void)
{
	uint32_t next = timer_left_ms(), now;
	emmc_power_off();
	if (irq_waiting())
		return false;
	bool armed = wdt_armed();
	if (!cpu_clock_suspend() || !s2mps14_alarm(sleep_secs(next), &now)) {
		s2mps14_alarm(0, NULL);
		cpu_clock_resume();
		if (!asleep.failed++)
			log_printf("idle: no sleep, the clock or its alarm is not set\n");
		return false;
	}
	sleep_anchor(&rtc_clock, now, time_ms());
	s2mps14_sleep_supplies(true);
	uint64_t start = timer_count();
	bool done = sleep_through(start);
	s2mps14_sleep_supplies(false);
	s2mps14_alarm(0, NULL);
	if (done && rtc_refresh(&now))
		timer_advance(sleep_catch_up(&rtc_clock, now, time_ms()));
	unused_resume();
	cpu_clock_resume();
	clock_down_set(true);
	wdt_unguard(armed);
	boot_stage(BOOT_STAGE("up  "));
	uint64_t spent = timer_count() - start;
	if (done) {
		asleep.entries++;
		asleep.counts += spent;
		sboot_check();
	} else if (!asleep.failed++) {
		log_printf("idle: sleep refused, wakeup %08lx %08lx\n", last_stat, last_stat2);
	}
	return done;
}

/* Masked: an event before this point is seen here, one after it ends the wfi. */
void cpu_idle(bool deep)
{
	__asm__ volatile("cpsid i" ::: "memory");
	if (!sched_pending()) {
		bool done = false;
		if (deep && limit >= IDLE_CLUSTER && !(blocked_by = blocked(true)))
			done = sleep_enter();
		if (!done && deep && limit >= IDLE_CORE && !(blocked_by = blocked(false)))
			done = aftr_enter();
		if (clock_down_cleared)
			clock_down_set(true);
		if (!done)
			wfi();
	}
	__asm__ volatile("cpsie i" ::: "memory");
}

void cpu_idle_limit(enum idle_level level)
{
	limit = level;
}

void cpu_idle_stats(uint32_t *collapses, uint32_t *cluster_collapses, uint32_t *bailouts)
{
	*collapses = aftr.entries;
	*cluster_collapses = asleep.entries;
	*bailouts = aftr.failed + asleep.failed;
}

static uint32_t permille(uint64_t part, uint64_t whole)
{
	return whole ? (uint32_t)(part * 1000 / whole) : 0;
}

void cpu_idle_text(char *buf, size_t size)
{
	uint64_t now = timer_count(), whole = now - line_t;
	uint32_t aftr_share = permille(aftr.counts - line_aftr, whole),
		 sleep_share = permille(asleep.counts - line_asleep, whole);
	line_t = now;
	line_aftr = aftr.counts;
	line_asleep = asleep.counts;
	buf[0] = 0;
	if (limit == IDLE_WFI)
		return;
	char names[64];
	idle_block_names(blocked_by, names, sizeof names);
	snprintf(buf, size, ", aftr %lu.%lu%% sleep %lu.%lu%%, held by %s", aftr_share / 10,
		 aftr_share % 10, sleep_share / 10, sleep_share % 10, names);
}

void cpu_idle_status(say_fn say)
{
	static const char *const levels[] = { "wfi", "core (aftr)", "gdhs (aftr)",
					      "cluster (sleep)" };
	char aftr_names[96], sleep_names[96];
	idle_block_names(blocked(false), aftr_names, sizeof aftr_names);
	idle_block_names(blocked(true), sleep_names, sizeof sleep_names);
	say("idle down to %s\n", levels[limit]);
	say("aftr %lu, %lu refused, %lu s; sleep %lu, %lu refused, %lu s; last wakeup %08lx %08lx\n",
	    aftr.entries, aftr.failed, (uint32_t)(aftr.counts / timer_hz()), asleep.entries,
	    asleep.failed, (uint32_t)(asleep.counts / timer_hz()), last_stat, last_stat2);
	say("now aftr held by %s, sleep by %s\n", aftr_names, sleep_names);
}
