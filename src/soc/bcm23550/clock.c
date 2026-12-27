/* Clocks. Each clock manager takes a key before it can be written, has
 * gates that report whether their clock runs, and a policy engine that
 * has to be stopped around a change of what a policy lets run or how
 * fast. Their status is waited for by counting reads, as the timer's own
 * clock is set up with these.
 *
 * u-boot leaves the processor on a PLL channel, in the policy the power
 * manager picked. Awake while nothing is drawn, the processor runs at
 * the fixed 312 MHz in that same policy, the vendor's lowest operating
 * point; asleep, from the crystal on the economy voltage. Neither needs
 * a change to the PLL. Nothing here goes
 * faster than u-boot left it, as the supply's voltage for it is not
 * known. */
#include "asteroid.h"

#define WR_ACCESS     0x000
#define POLICY_FREQ   0x008
#define POLICY_CTL    0x00c
#define POLICY_GO     BIT(0)
#define POLICY_GO_ATL BIT(2) /* load the active policy */
#define LVM_EN        0x034
#define LVM_STOP      BIT(0)
/* The root clock manager's idle power-down controls. */
#define ROOT_DIG_CLKGATE     0x218
#define DIG_CH0_1_EN         (BIT(0) | BIT(2))
#define ROOT_PLL0A           0xc00
#define ROOT_PLL1A           0xc30
#define PLL_IDLE_PWRDWN_OVR  BIT(4)
#define ROOT_CRYSTALCTL      0xc60
#define XTAL_IDLE_PWRDWN_OVR BIT(27)
/* REF_312M, VAR_312M, FRAC_1M, REF_48M and VAR_48M: left on by
 * software, each keeps the crystal on in deep sleep. */
#define GATE_SW_SEL BIT(1)
static const uint16_t root_autogated[] = { 0x200, 0x204, 0x214, 0x21c, 0x220 };
#define VLT_PERI   0x030
#define VLT0_3     0x040
#define VLT4_7     0x044
#define POLICY_DBG 0xec0
/* The processor's manager only. */
#define KPROC_ALL_CLK_IDLE 0x404
#define ALL_CLK_IDLE_EN    BIT(0)
#define PLLARMA            0xc00
#define PLLARMB            0xc04
#define PLLARMC            0xc08 /* channel 0's divider */
#define PLLARMCTRL5        0xc20 /* channel 1's */
/* The power manager's use of the PMU's bus, for the log. */
#define PWRMGR_I2C_ENABLE (PWRMGR_BASE + 0x4100)

#define FREQ_ID_XTAL 0
#define FREQ_ID_312M 4
#define FREQ_ID_PLL0 6
#define FREQ_ID_PLL1 7
/* The power manager's voltage table entries for the processor. */
#define VLT_A9_ECO         0x8
#define VLT_A9_TURBO       0xc
#define VLT_A9_SUPER_TURBO 0xe
#define CRYSTAL_HZ         26000000u
#define SLOW_HZ            312000000u
#define POLL_READS         100000

static const uint32_t ccus[] = { ROOT_CCU_BASE, KHUBAON_CCU_BASE, KHUB_CCU_BASE, KPM_CCU_BASE,
				 KPS_CCU_BASE,  KPROC_CCU_BASE,   MM_CCU_BASE };

/* How many users have each manager open, and its key register from
 * before the first: one found open is left open. */
static struct {
	uint8_t users;
	uint32_t before;
} opened[ARRAY_SIZE(ccus)];

static uint32_t policy, fast_id = FREQ_ID_312M, cur_id = FREQ_ID_312M;
static bool can_slow, asleep, idle, parked, volt_set;

static uint32_t access_open(uint32_t base)
{
	uint32_t before = readl(base + WR_ACCESS);
	writel((before & BIT(31)) | CCU_WR_ACCESS_KEY, base + WR_ACCESS);
	return before;
}

static void access_restore(uint32_t base, uint32_t before)
{
	writel((before & (BIT(31) | BIT(0))) | CCU_WR_ACCESS_LOCK, base + WR_ACCESS);
}

static int ccu_index(uint32_t ccu)
{
	for (unsigned i = 0; i < ARRAY_SIZE(ccus); i++)
		if (ccus[i] == ccu)
			return (int)i;
	return -1;
}

void ccu_unlock(uint32_t ccu)
{
	uint32_t flags = irq_save();
	int i = ccu_index(ccu);
	if (i < 0)
		access_open(ccu);
	else if (!opened[i].users++)
		opened[i].before = access_open(ccu);
	irq_restore(flags);
}

void ccu_lock(uint32_t ccu)
{
	uint32_t flags = irq_save();
	int i = ccu_index(ccu);
	if (i < 0)
		access_restore(ccu, 0);
	else if (opened[i].users && !--opened[i].users)
		access_restore(ccu, opened[i].before);
	irq_restore(flags);
}

static bool settles(uint32_t reg, uint32_t mask, uint32_t want)
{
	for (unsigned i = 0; i < POLL_READS; i++)
		if ((readl(reg) & mask) == want)
			return true;
	return false;
}

bool ccu_gate(uint32_t ccu, uint32_t reg_off, uint32_t en_bit, uint32_t stpr_bit, bool on)
{
	ccu_unlock(ccu);
	uint32_t flags = irq_save();
	uint32_t gate = readl(ccu + reg_off);
	writel(on ? gate | en_bit : gate & ~en_bit, ccu + reg_off);
	irq_restore(flags);
	bool ok = settles(ccu + reg_off, stpr_bit, on ? stpr_bit : 0);
	ccu_lock(ccu);
	return ok;
}

static bool policy_stop(uint32_t ccu)
{
	writel(LVM_STOP, ccu + LVM_EN);
	return settles(ccu + LVM_EN, LVM_STOP, 0);
}

static bool policy_go(uint32_t ccu)
{
	writel(readl(ccu + POLICY_CTL) | POLICY_GO | POLICY_GO_ATL, ccu + POLICY_CTL);
	return settles(ccu + POLICY_CTL, POLICY_GO, 0);
}

bool ccu_policy_mask(uint32_t ccu, uint32_t mask_off, uint32_t bit, bool on)
{
	ccu_unlock(ccu);
	uint32_t flags = irq_save();
	bool ok = policy_stop(ccu);
	if (ok) {
		for (unsigned p = 0; p < 4; p++) {
			uint32_t mask = readl(ccu + mask_off + 4 * p);
			writel(on ? mask | bit : mask & ~bit, ccu + mask_off + 4 * p);
		}
		ok = policy_go(ccu);
	}
	irq_restore(flags);
	ccu_lock(ccu);
	return ok;
}

void ccu_div_trigger(uint32_t ccu, uint32_t trig_off, uint32_t bit)
{
	ccu_unlock(ccu);
	uint32_t flags = irq_save();
	writel(readl(ccu + trig_off) | bit, ccu + trig_off);
	irq_restore(flags);
	settles(ccu + trig_off, bit, 0);
	ccu_lock(ccu);
}

/* Resets are active low. */
void rst_assert(uint32_t rst_base, uint32_t reg_off, uint32_t bit, bool hold_in_reset)
{
	uint32_t flags = irq_save();
	uint32_t before = access_open(rst_base);
	uint32_t rstn = readl(rst_base + reg_off);
	writel(hold_in_reset ? rstn & ~bit : rstn | bit, rst_base + reg_off);
	access_restore(rst_base, before);
	irq_restore(flags);
}

void rst_pulse(uint32_t rst_base, uint32_t reg_off, uint32_t bit, uint32_t hold_us)
{
	rst_assert(rst_base, reg_off, bit, true);
	delay_us(hold_us);
	rst_assert(rst_base, reg_off, bit, false);
}

static uint32_t pll_div(uint32_t reg)
{
	uint32_t div = readl(KPROC_CCU_BASE + reg) & 0xff;
	return div ? div : 256;
}

static uint32_t freq_hz(uint32_t id)
{
	static const uint32_t fixed[] = { 26000000,  52000000,  156000000,
					  156000000, 312000000, 312000000 };
	if (id < ARRAY_SIZE(fixed))
		return fixed[id];
	uint32_t a = readl(KPROC_CCU_BASE + PLLARMA), pdiv = a >> 24 & 7, ndiv = a >> 8 & 0x3ff;
	uint32_t frac = readl(KPROC_CCU_BASE + PLLARMB) & 0xfffff;
	uint64_t vco = ((uint64_t)CRYSTAL_HZ * (((ndiv ? ndiv : 512) << 20) + frac) >> 20) /
		       (pdiv ? pdiv : 8);
	return (uint32_t)(vco / pll_div(id == FREQ_ID_PLL0 ? PLLARMC : PLLARMCTRL5));
}

/* Which voltage the power manager asks the PMU for after each frequency,
 * as entries in its voltage table. u-boot leaves the economy entry on
 * all of them, which would drop the CPU rail under the slow clock.
 * u-boot's own frequency keeps the top entry it runs on now, whatever
 * its PLL divider. Loaded once the sequencer runs: a request without it
 * stalls the processor. */
void cpu_clock_freq_volt(void)
{
	uint8_t volt[8] = { VLT_A9_ECO,   VLT_A9_ECO, VLT_A9_ECO,   VLT_A9_ECO,
			    VLT_A9_TURBO, VLT_A9_ECO, VLT_A9_TURBO, VLT_A9_SUPER_TURBO };
	if (fast_id >= FREQ_ID_PLL0)
		volt[fast_id] = VLT_A9_SUPER_TURBO;
	uint32_t lo = 0, hi = 0;
	for (unsigned i = 0; i < 4; i++) {
		lo |= (uint32_t)volt[i] << 8 * i;
		hi |= (uint32_t)volt[i + 4] << 8 * i;
	}
	ccu_unlock(KPROC_CCU_BASE);
	uint32_t flags = irq_save();
	bool ok = policy_stop(KPROC_CCU_BASE);
	if (ok) {
		writel(lo, KPROC_CCU_BASE + VLT0_3);
		writel(hi, KPROC_CCU_BASE + VLT4_7);
		ok = policy_go(KPROC_CCU_BASE);
	}
	irq_restore(flags);
	ccu_lock(KPROC_CCU_BASE);
	if (!ok) {
		can_slow = false;
		log_printf("clock: cpu voltage table did not load, dbg %08lx\n",
			   readl(KPROC_CCU_BASE + POLICY_DBG));
	}
	volt_set = ok;
}

/* The vendor kernel's tables, written into the first entries only.
 * MM's manager packs its fields four bits apart. */
static const struct freq_volt {
	uint32_t ccu;
	const char *name;
	uint8_t count, shift;
	uint8_t peri[2];
	uint8_t volt[8];
} freq_volts[] = {
	{ KHUB_CCU_BASE, "hub", 7, 8, { 0x9, 0xd }, { 0x9, 0x9, 0x9, 0x9, 0x9, 0x9, 0x9 } },
	{ KHUBAON_CCU_BASE, "aon", 5, 8, { 0x9, 0xd }, { 0x9, 0x9, 0x9, 0x9, 0x9 } },
	{ KPS_CCU_BASE, "slave", 6, 8, { 0x9, 0xd }, { 0x9, 0x9, 0x9, 0x9, 0x9, 0x9 } },
	{ KPM_CCU_BASE, "master", 8, 8, { 0x9, 0xd }, { 0x9, 0x9, 0x9, 0x9, 0x9, 0x9, 0x9, 0x9 } },
	{ MM_CCU_BASE, "mm", 7, 4, { 0x9, 0xd }, { 0x9, 0x9, 0x9, 0x9, 0xb, 0xd, 0xf } },
	{ BMDM_CCU_BASE, "bmdm", 8, 8, { 0x9, 0xb }, { 0x9, 0x9, 0x9, 0x9, 0x9, 0xb, 0xd, 0xd } },
	{ DSP_CCU_BASE, "dsp", 8, 8, { 0 }, { 0x9, 0x9, 0x9, 0xb, 0xd, 0xd, 0xd, 0xd } },
};

bool ccu_freq_volt(uint32_t ccu)
{
	const struct freq_volt *t = NULL;
	for (unsigned i = 0; i < ARRAY_SIZE(freq_volts); i++)
		if (freq_volts[i].ccu == ccu)
			t = &freq_volts[i];
	if (!t)
		return false;
	uint32_t flags = irq_save();
	uint32_t before = access_open(ccu);
	bool ok = policy_stop(ccu);
	if (ok) {
		for (unsigned i = 0; i < t->count; i++) {
			uint32_t reg = ccu + (i < 4 ? VLT0_3 : VLT4_7), s = i % 4 * t->shift;
			writel((readl(reg) & ~(0xfu << s)) | (uint32_t)t->volt[i] << s, reg);
		}
		if (t->peri[0]) {
			uint32_t v = readl(ccu + VLT_PERI) & ~(0xfu | 0xfu << t->shift);
			writel(v | t->peri[0] | (uint32_t)t->peri[1] << t->shift, ccu + VLT_PERI);
		}
		ok = policy_go(ccu);
	}
	access_restore(ccu, before);
	irq_restore(flags);
	if (!ok)
		log_printf("clock: %s voltage table did not load, dbg %08lx\n", t->name,
			   readl(ccu + POLICY_DBG));
	return ok;
}

void cpu_clock_init(void)
{
	ccu_unlock(ROOT_CCU_BASE);
	writel(readl(ROOT_CCU_BASE + ROOT_PLL0A) | PLL_IDLE_PWRDWN_OVR, ROOT_CCU_BASE + ROOT_PLL0A);
	writel(readl(ROOT_CCU_BASE + ROOT_PLL1A) | PLL_IDLE_PWRDWN_OVR, ROOT_CCU_BASE + ROOT_PLL1A);
	writel(readl(ROOT_CCU_BASE + ROOT_CRYSTALCTL) | XTAL_IDLE_PWRDWN_OVR,
	       ROOT_CCU_BASE + ROOT_CRYSTALCTL);
	writel(readl(ROOT_CCU_BASE + ROOT_DIG_CLKGATE) & ~DIG_CH0_1_EN,
	       ROOT_CCU_BASE + ROOT_DIG_CLKGATE);
	for (unsigned i = 0; i < ARRAY_SIZE(root_autogated); i++) {
		uint32_t gate = ROOT_CCU_BASE + root_autogated[i];
		writel(readl(gate) & ~GATE_SW_SEL, gate);
	}
	ccu_lock(ROOT_CCU_BASE);

	ccu_unlock(KPROC_CCU_BASE);
	writel(readl(KPROC_CCU_BASE + KPROC_ALL_CLK_IDLE) | ALL_CLK_IDLE_EN,
	       KPROC_CCU_BASE + KPROC_ALL_CLK_IDLE);
	ccu_lock(KPROC_CCU_BASE);

	uint32_t dbg = readl(KPROC_CCU_BASE + POLICY_DBG);
	policy = dbg >> 4 & 3;
	fast_id = dbg >> 12 & 7;
	can_slow = fast_id >= FREQ_ID_PLL0 && freq_hz(fast_id) > SLOW_HZ;
}

void cpu_clock_log(void)
{
	uint32_t dbg = readl(KPROC_CCU_BASE + POLICY_DBG), id = dbg >> 12 & 7;
	log_printf("clock: cpu %lu MHz, freq id %lu in policy %lu, at boot id %lu in policy %lu\n",
		   freq_hz(id) / 1000000, id, dbg >> 4 & 3, fast_id, policy);
	log_printf("clock: policy freq %08lx dbg %08lx, volt %08lx %08lx, pll %08lx %08lx %08lx "
		   "%08lx\n",
		   readl(KPROC_CCU_BASE + POLICY_FREQ), dbg, readl(KPROC_CCU_BASE + VLT0_3),
		   readl(KPROC_CCU_BASE + VLT4_7), readl(KPROC_CCU_BASE + PLLARMA),
		   readl(KPROC_CCU_BASE + PLLARMB), readl(KPROC_CCU_BASE + PLLARMC),
		   readl(KPROC_CCU_BASE + PLLARMCTRL5));
	log_printf("clock: chip %08lx, power manager islands %08lx, i2c %08lx\n",
		   readl(CHIPREG_BASE), readl(PWRMGR_PI_DEFAULT_STATE), readl(PWRMGR_I2C_ENABLE));
}

static bool set_freq(uint32_t id)
{
	uint32_t shift = 8 * policy;
	ccu_unlock(KPROC_CCU_BASE);
	uint32_t flags = irq_save();
	bool ok = policy_stop(KPROC_CCU_BASE);
	if (ok) {
		writel((readl(KPROC_CCU_BASE + POLICY_FREQ) & ~(7u << shift)) | id << shift,
		       KPROC_CCU_BASE + POLICY_FREQ);
		ok = policy_go(KPROC_CCU_BASE);
	}
	irq_restore(flags);
	ccu_lock(KPROC_CCU_BASE);
	return ok;
}

static void apply(void)
{
	uint32_t want = asleep ? FREQ_ID_XTAL : idle || parked ? FREQ_ID_312M : fast_id;
	if (!can_slow || !volt_set)
		return;
	/* The power manager moves the processor to another policy some time
	 * after its events are set up. Follow it only to one running at
	 * u-boot's speed, and put the one left back to that speed first. */
	uint32_t now = readl(KPROC_CCU_BASE + POLICY_DBG) >> 4 & 3;
	if (now != policy) {
		if ((readl(KPROC_CCU_BASE + POLICY_FREQ) >> 8 * now & 7) != fast_id)
			return;
		if (cur_id != fast_id)
			set_freq(fast_id);
		log_printf("clock: cpu policy %lu -> %lu\n", policy, now);
		policy = now;
		cur_id = fast_id;
	}
	if (want == cur_id)
		return;
	if (!set_freq(want)) {
		can_slow = false;
		log_printf("clock: cpu policy change did not finish, dbg %08lx\n",
			   readl(KPROC_CCU_BASE + POLICY_DBG));
		return;
	}
	cur_id = want;
}

void cpu_clock_policy_sync(void)
{
	apply();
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

/* The PLL powers down by itself once nothing runs from it. */
void cpu_clock_park(void)
{
	parked = true;
	apply();
}

void cpu_clock_unpark(void)
{
	parked = false;
	apply();
}
