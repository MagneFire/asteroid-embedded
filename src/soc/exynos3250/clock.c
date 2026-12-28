/* A reset puts S-Boot's voltage back first, a watchdog bite cannot. */
#include <string.h>
#include "asteroid.h"
#include "console/console.h"
#include "cpu_opp.h"

#define CMU_CPU            (CMU_BASE + 0x10000u)
#define APLL_LOCK          (CMU_CPU + 0x4000u)
#define APLL_CON0          (CMU_CPU + 0x4100u)
#define APLL_LOCKED        BIT(29)
#define APLL_LOCK_PER_PDIV 270u
#define SRC_CPU            (CMU_CPU + 0x4200u)
#define SRC_CORE_MPLL      BIT(16)
#define SRC_MPLL_PRE       BIT(24)
#define MUX_STAT_CPU       (CMU_CPU + 0x4400u)
#define MUX_CORE(v)        ((v) >> 16 & 7u)
#define MUX_CORE_APLL      1u
#define MUX_CORE_MPLL      2u
#define DIV_CPU0           (CMU_CPU + 0x4500u)
#define DIV_CPU1           (CMU_CPU + 0x4504u)
#define DIV_STAT_CPU0      (CMU_CPU + 0x4600u)
#define DIV_STAT_CPU0_BUSY 0x11111111u
#define DIV_STAT_CPU1      (CMU_CPU + 0x4604u)
#define DIV_STAT_CPU1_BUSY 0x111u
#define ARM_EMA_CTRL       (CMU_CPU + 0x5008u)
#define EMA_MASK           0x3fu
#define EMA_SCALED         0x24u

#define PMU_DEBUG      (PMU_BASE + 0xa00u)
#define CLKOUT_DISABLE BIT(0)

#define CHIP_ID(n)   (0x10000000u + (n))
#define GATE_CHIP_ID BIT(0)

#define SLOW_MHZ 200u
#define STEP_US  1000u
/* The PMIC's slowest ramp. */
#define RAMP_UV_PER_US 6250u
#define SETTLE_US      50u
#define MEASURE_US     500u

static const struct cpu_opp *fast, *slow, *now, *held;
static uint8_t boot_sel, sel_now;
static uint32_t boot_ema;
static bool scaled, asleep, idle, stuck;
static uint32_t changes, failures;

static void scale(void);

static uint32_t measure_mhz(void)
{
	uint32_t a, b, pmcr;
	uint32_t flags = irq_save();
	__asm__ volatile("mrc p15, 0, %0, c9, c12, 0" : "=r"(pmcr));
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 0" ::"r"((pmcr & ~BIT(3)) | BIT(0)));
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 1" ::"r"(BIT(31)));
	isb();
	uint64_t t0 = timer_count(), t1;
	__asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(a));
	do
		t1 = timer_count();
	while (t1 - t0 < (uint64_t)MEASURE_US * XUSBXTI_HZ / 1000000);
	__asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(b));
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 0" ::"r"(pmcr));
	irq_restore(flags);
	return (uint32_t)((uint64_t)(b - a) * (XUSBXTI_HZ / 1000000) / (uint32_t)(t1 - t0));
}

static bool measures(const struct cpu_opp *o, uint32_t *mhz)
{
	*mhz = measure_mhz();
	return !*mhz || (*mhz * 100 > o->mhz * 97u && *mhz * 100 < o->mhz * 103u);
}

static bool dividers(uint32_t div0)
{
	writel((readl(DIV_CPU0) & ~DIV_CPU0_MASK) | div0, DIV_CPU0);
	if (!reg_wait(DIV_STAT_CPU0, DIV_STAT_CPU0_BUSY, 0, STEP_US))
		return false;
	writel((readl(DIV_CPU1) & ~DIV_CPU1_MASK) | cpu_opp_div1, DIV_CPU1);
	return reg_wait(DIV_STAT_CPU1, DIV_STAT_CPU1_BUSY, 0, STEP_US);
}

static bool core_from(uint32_t src, uint32_t stat)
{
	writel((readl(SRC_CPU) & ~SRC_CORE_MPLL) | src, SRC_CPU);
	return reg_wait(MUX_STAT_CPU, 7u << 16, stat << 16, STEP_US);
}

/* Stays on MPLL if the PLL does not lock, which the voltage held is enough for. */
static bool relock(const struct cpu_opp *to)
{
	if (!core_from(SRC_CORE_MPLL, MUX_CORE_MPLL)) {
		core_from(0, MUX_CORE_APLL);
		return false;
	}
	writel((to->pms >> 8 & 0x3f) * APLL_LOCK_PER_PDIV, APLL_LOCK);
	writel((readl(APLL_CON0) & ~APLL_PMS_MASK) | to->pms, APLL_CON0);
	delay_us(1);
	return reg_wait(APLL_CON0, APLL_LOCKED, APLL_LOCKED, STEP_US) &&
	       core_from(0, MUX_CORE_APLL);
}

/* Larger dividers go in first and come out last, so nothing behind them is too fast. */
static bool set_rate(const struct cpu_opp *to)
{
	uint32_t flags = irq_save();
	bool done = dividers(cpu_opp_calc_change_div0(now, to));
	if (done && cpu_opp_has_same_vco(now, to))
		writel((readl(APLL_CON0) & ~APLL_PMS_MASK) | to->pms, APLL_CON0);
	else if (done)
		done = relock(to);
	done = done && cpu_opp_by_pms(readl(APLL_CON0)) == to &&
	       MUX_CORE(readl(MUX_STAT_CPU)) == MUX_CORE_APLL;
	if (done)
		done = dividers(to->div0);
	irq_restore(flags);
	return done;
}

static bool supply(uint32_t uv)
{
	uint8_t sel;
	if (!buck_calc_sel(uv, &sel))
		return false;
	if (sel == sel_now)
		return true;
	uint32_t old = buck_calc_uv(sel_now);
	int ret = s2mps14_set_cpu_supply(sel);
	if (ret) {
		/* Either voltage, so the next change writes it again. */
		sel_now = 0;
		return false;
	}
	if (uv > old)
		delay_us((uv - old) / RAMP_UV_PER_US + SETTLE_US);
	sel_now = sel;
	return true;
}

static void fail(const char *what, const struct cpu_opp *to)
{
	if (!failures++)
		log_printf("clock: %s for %u MHz failed, apll %08lx mux %08lx div %08lx\n", what,
			   to->mhz, readl(APLL_CON0), readl(MUX_STAT_CPU), readl(DIV_CPU0));
}

static bool set_opp(const struct cpu_opp *target)
{
	if (target == now)
		return true;
	if (stuck)
		return false;
	if (!supply(cpu_opp_calc_change_uv(now, target, fast, buck_calc_uv(boot_sel)))) {
		fail("supply", target);
		return false;
	}
	if (!set_rate(target)) {
		stuck = true;
		fail("rate", target);
		return false;
	}
	now = target;
	changes++;
	if (!supply(cpu_opp_calc_uv(target, fast, buck_calc_uv(boot_sel))))
		fail("lower supply", target);
	return true;
}

static void ema(uint32_t v)
{
	writel((readl(ARM_EMA_CTRL) & ~EMA_MASK) | (v & EMA_MASK), ARM_EMA_CTRL);
}

static void apply(void)
{
	if (scaled)
		set_opp(held ? held : asleep || idle ? slow : fast);
}

void cpu_clock_init(void)
{
	writel(readl(PMU_DEBUG) | CLKOUT_DISABLE, PMU_DEBUG);
}

void cpu_clock_log(void)
{
	uint32_t con = readl(APLL_CON0);
	log_printf("clock: apll %08lx = %lu Hz, mux %08lx, div %08lx %08lx, core at %lu MHz\n", con,
		   apll_calc_hz(con, XUSBXTI_HZ), readl(MUX_STAT_CPU), readl(DIV_CPU0),
		   readl(DIV_CPU1), measure_mhz());
}

static void chip_id_log(void)
{
	uint32_t gate = readl(CMU_GATE_IP_PERIR);
	writel(gate | GATE_CHIP_ID, CMU_GATE_IP_PERIR);
	log_printf("clock: chip id %08lx %08lx, ema %08lx\n", readl(CHIP_ID(4)), readl(CHIP_ID(8)),
		   boot_ema);
	writel(gate, CMU_GATE_IP_PERIR);
}

void cpu_clock_scale_init(void)
{
	const struct cpu_opp *boot = cpu_opp_by_pms(readl(APLL_CON0));
	const char *why = NULL;
	uint32_t mhz = 0;
	boot_ema = readl(ARM_EMA_CTRL);
	chip_id_log();
	if (!s2mps14_read_cpu_supply(&boot_sel))
		why = "no supply reading";
	else if (buck_calc_uv(boot_sel) > CPU_UV_MAX)
		why = "supply above the table's";
	else if (!boot || !(readl(APLL_CON0) & APLL_LOCKED))
		why = "unknown pll setting";
	else if (MUX_CORE(readl(MUX_STAT_CPU)) != MUX_CORE_APLL ||
		 (readl(DIV_CPU0) & DIV_CPU0_CORES))
		why = "core not straight from the pll";
	else if (!measures(boot, &mhz))
		why = "other rate measured";
	else if (!(readl(SRC_CPU) & SRC_MPLL_PRE) || cmu_read_mpll_pre_hz() != CPU_RELOCK_HZ)
		why = "mpll not at 400 MHz";
	else if (boot->mhz < CPU_RELOCK_HZ / 1000000)
		why = "slow already";
	log_printf("clock: cpu %u MHz (%lu measured) at %lu uV%s%s\n", boot ? boot->mhz : 0, mhz,
		   buck_calc_uv(boot_sel), why ? ", cannot scale: " : "", why ? why : "");
	if (why)
		return;
	sel_now = boot_sel;
	now = fast = boot;
	slow = cpu_opp_by_mhz(SLOW_MHZ);
	scale();
}

static void scale(void)
{
	static bool tried;
	if (scaled || stuck || !fast)
		return;
	ema(EMA_SCALED);
	scaled = true;
	if (tried)
		return;
	tried = true;
	uint32_t mhz = 0, slow_mhz;
	bool works = set_opp(slow) && measures(slow, &mhz);
	slow_mhz = mhz;
	works = set_opp(fast) && works && measures(fast, &mhz);
	log_printf("clock: %u MHz (%lu measured) and back at %u MHz (%lu): %s\n", slow->mhz,
		   slow_mhz, fast->mhz, mhz, works ? "scaling on" : "scaling off");
	if (!works)
		stuck = true;
}

static void unscale(void)
{
	if (!scaled || !set_opp(fast) || !cpu_clock_boot_supply())
		return;
	ema(boot_ema);
	scaled = false;
	held = NULL;
}

void cpu_clock_set_mode(enum cpu_clock_mode mode)
{
	asleep = mode == CPU_CLOCK_SLOW;
	apply();
}

void cpu_clock_set_idle(bool enabled)
{
	idle = enabled;
	apply();
}

bool cpu_clock_is_slow(void)
{
	return asleep;
}

void cpu_clock_park(void)
{
}

void cpu_clock_unpark(void)
{
}

/* After a transfer the reset cut short, the first try only frees the bus. */
bool cpu_clock_boot_supply(void)
{
	if (!fast || sel_now == boot_sel)
		return true;
	for (unsigned i = 0; i < 3; i++)
		if (supply(buck_calc_uv(boot_sel))) {
			delay_us(SETTLE_US);
			return true;
		}
	return false;
}

bool cpu_clock_suspend(void)
{
	return !fast || (set_opp(fast) && cpu_clock_boot_supply());
}

void cpu_clock_resume(void)
{
	if (!fast || stuck)
		return;
	const struct cpu_opp *opp = cpu_opp_by_pms(readl(APLL_CON0));
	if (!opp || MUX_CORE(readl(MUX_STAT_CPU)) != MUX_CORE_APLL ||
	    (readl(DIV_CPU0) & DIV_CPU0_CORES)) {
		stuck = true;
		fail("resume", fast);
		return;
	}
	now = opp;
	if (!scaled) {
		if (opp != fast)
			log_printf("clock: back at %u MHz, was %u\n", opp->mhz, fast->mhz);
		fast = opp;
		return;
	}
	ema(EMA_SCALED);
	apply();
}

void cpu_clock_command(const char *args, say_fn say)
{
	uint32_t mhz;
	if (!strcmp(args, "auto")) {
		held = NULL;
		scale();
	} else if (!strcmp(args, "fast")) {
		unscale();
	} else if (*args) {
		const struct cpu_opp *o = console_parse_num(&args, 10, &mhz) ? cpu_opp_by_mhz(mhz) :
									       NULL;
		if (!fast || !o || o->mhz > fast->mhz) {
			say("usage: cpu [auto | fast | <100 to %u MHz>]\n", fast ? fast->mhz : 0);
			return;
		}
		held = o;
		scale();
	}
	apply();
	uint8_t sel = 0;
	s2mps14_read_cpu_supply(&sel);
	say("cpu: %s, %lu MHz measured, pll %lu Hz, supply %lu uV, %lu changes, %lu failed%s\n",
	    !scaled ? "as the bootloader left it" :
	    held    ? "held" :
		      "scaled",
	    measure_mhz(), apll_calc_hz(readl(APLL_CON0), XUSBXTI_HZ), buck_calc_uv(sel), changes,
	    failures, stuck ? ", stuck" : "");
}
