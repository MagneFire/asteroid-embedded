/* Idle and the Kona power manager. Idle is a wait for an interrupt,
 * with the power manager set up to follow its event policies: the
 * multimedia island is power-gated around the display link resting,
 * with its CCU registers saved across shutdown, and the wake pins and
 * timers are events. The ARM island stays on: it only powers down
 * through the CDC's dormant, as the vendor does. */
#include "asteroid.h"
#include "sched.h"

#define EV_ACTIVE BIT(0)
#define EV_NEG    BIT(1)
#define EV_POS    BIT(2)
#define EV_BOTH   (EV_NEG | EV_POS)

#define PI_OVR_ARM_CORE   BIT(0)
#define PI_OVR_MM         BIT(2)
#define PI_OVR_ARM_SUBSYS BIT(3)
#define PI_OVR_HUB_SW     BIT(4)
#define PI_OVR_HUB_AON    BIT(5)
#define PI_OVR_ALL \
	(PI_OVR_ARM_CORE | PI_OVR_MM | PI_OVR_ARM_SUBSYS | PI_OVR_HUB_SW | PI_OVR_HUB_AON)
#define ARM_CORE_DORMANT_DISABLE BIT(16)
#define POWER_OK_MASK            BIT(21)
#define IGNORE_DAP_POWERUPREQ    BIT(22)

#define PWRMGR_PC_PIN_OVERRIDE (PWRMGR_BASE + 0x4028u)
#define PC0_CLKREQ_OVR_EN      BIT(4)
#define PC0_CLKREQ_OVR_VAL     BIT(8)
#define PC_OVR_CLEAR           (BIT(5) | BIT(6) | BIT(7) | BIT(12) | BIT(13) | BIT(14) | BIT(15))

#define PWRMGR_MM_ON_COUNTER   (PWRMGR_BASE + 0x4040u)
#define PI_COUNTER_EN          BIT(31)
#define PI_COUNTER_MASK        0x3fffffffu
#define MEMC_BASE              0x35008000u
#define MEMC_APPS_MIN_PWR      (MEMC_BASE + 0x150u)
#define MEMC_MODEM_MIN_PWR     (MEMC_BASE + 0x154u)
#define MEMC_PWR_PENDING       (MEMC_BASE + 0x158u)
#define MEMC_DSP_MIN_PWR       (MEMC_BASE + 0x17cu)
#define MEMC_APPS_MIN_PENDING  BIT(1)
#define MEMC_MODEM_MIN_PENDING BIT(2)
#define MEMC_DSP_MIN_PENDING   BIT(3)

#define CHIPREG_PERIPH_SPARE_CTRL1 (CHIPREG_BASE + 0x34u)
#define TIMER_WU_EVENT_SEL         (3u << 16)

#define ROOT_PLL1CTRL0       (ROOT_CCU_BASE + 0xc3cu)
#define PLL1_8PHASE_EN       BIT(23)
#define ROOT_PLL1CTRL3       (ROOT_CCU_BASE + 0xc48u)
#define PLL1_8PHASE_DEGLITCH BIT(22)
#define ROOT_VARVDD_CLKEN    (ROOT_CCU_BASE + 0xe14u)
#define VAR_500M_SW_EN       BIT(7)

#define MM_POLICY_CTL (MM_CCU_BASE + 0x00cu)
#define MM_LVM_EN     (MM_CCU_BASE + 0x034u)
#define POLICY_GO     BIT(0)
#define POLICY_GO_ATL BIT(2)
#define LVM_STOP      BIT(0)

#define PM_OFF                     0u
#define PM_RET                     1u
#define PM_DFS                     5u
#define PM_POLICY_6                6u
#define POLICY_ENTRY(pol, ac, atl) (((pol) & 7u) | ((atl) ? BIT(3) : 0u) | ((ac) ? BIT(4) : 0u))

enum pi_id {
	PI_ARM_CORE,
	PI_MODEM,
	PI_MM,
	PI_HUB_SW,
	PI_HUB_AON,
	PI_ARM_SUBSYS,
};

static const struct {
	uint32_t base;
	uint8_t shift;
} pi_desc[] = {
	[PI_ARM_CORE] = { 0x0800u, 0 }, [PI_MODEM] = { 0x0800u, 5 },
	[PI_MM] = { 0x1000u, 8 },       [PI_HUB_SW] = { 0x1800u, 0 },
	[PI_HUB_AON] = { 0x1800u, 8 },  [PI_ARM_SUBSYS] = { 0x2000u, 0 },
};

enum {
	EV_UB2RX = 15,
	EV_TIMER0 = 96,
	EV_TIMER1 = 97,
	EV_TIMER2 = 98,
	EV_TIMER3 = 99,
	EV_TIMER4 = 100,
	EV_INT_TO_AC = 101,
	EV_SW0 = 117,
	EV_SW2 = 119,
};

#define OFF_UB2RX      0x03cu
#define OFF_GPIO_A     0x0b0u
#define OFF_TIMER0     0x180u
#define OFF_TIMER1     0x184u
#define OFF_TIMER2     0x188u
#define OFF_TIMER3     0x18cu
#define OFF_TIMER4     0x190u
#define OFF_INT_TO_AC  0x194u
#define OFF_MODEM_VREQ 0x1b4u
#define OFF_SW0        0x1d4u
#define OFF_SW1        0x1d8u
#define OFF_SW2        0x1dcu

/* SoC GPIO lines wired to PWRMGR GPIOxx_A_EVENT (events 44..69). */
static const struct {
	uint8_t gpio;
	uint8_t ev;
} gpio_a_map[] = {
	{ 29, 44 }, { 32, 45 }, { 33, 46 },  { 43, 47 },  { 44, 48 }, { 45, 49 }, { 46, 50 },
	{ 47, 51 }, { 48, 52 }, { 71, 53 },  { 72, 54 },  { 73, 55 }, { 74, 56 }, { 95, 57 },
	{ 96, 58 }, { 99, 59 }, { 100, 60 }, { 111, 61 }, { 18, 62 }, { 19, 63 }, { 20, 64 },
	{ 89, 65 }, { 90, 66 }, { 91, 67 },  { 92, 68 },  { 93, 69 },
};

/* MM CCU registers saved across MM island shutdown, omitting unimplemented
 * holes and read-only status words. */
static const uint16_t mm_save_offs[] = {
	0x008, 0x010, 0x014, 0x018, 0x01c, 0x020, 0x030, 0x040, 0x044, 0x280, 0x284,
	0x29c, 0xa00, 0xa04, 0xa08, 0xa0c, 0xa10, 0xa18, 0xa1c, 0xa24, 0xa28, 0xc00,
	0xc04, 0xc08, 0xc0c, 0xc10, 0xc14, 0xc18, 0xc20, 0xc24, 0xc2c, 0xe54,
};

static bool memc_ap_low;
static bool pwrmgr_ready, mm_on = true, mm_saved, mm_good = true, mm_volt, touch_wakes = true;
static uint8_t gpio_trig[ARRAY_SIZE(gpio_a_map)];
static uint32_t mm_regs[ARRAY_SIZE(mm_save_offs)];

/* Padded like the vendor's, which does not say what for. */
#define PAD ".rept 32\n mov r0, r0\n .endr\n"

static void __attribute__((noinline)) enter_wfi(void)
{
	__asm__ volatile(PAD "dmb\n wfi\n dmb\n" PAD ::: "memory");
}

static void set_policy(uint32_t off, enum pi_id pi, uint32_t pol, bool ac, bool atl)
{
	uint32_t addr = PWRMGR_BASE + pi_desc[pi].base + off;
	uint32_t shift = pi_desc[pi].shift;
	uint32_t v = readl(addr) & ~(0x1fu << shift);
	writel(v | (POLICY_ENTRY(pol, ac, atl) << shift), addr);
}

static void set_event_policies(uint32_t off, uint32_t modem, uint32_t arm, uint32_t subsys,
			       uint32_t aon, uint32_t hub, uint32_t mm)
{
	set_policy(off, PI_MODEM, modem, true, false);
	set_policy(off, PI_ARM_CORE, arm, true, false);
	set_policy(off, PI_ARM_SUBSYS, subsys, true, false);
	set_policy(off, PI_HUB_AON, aon, true, false);
	set_policy(off, PI_HUB_SW, hub, true, false);
	set_policy(off, PI_MM, mm, true, false);
}

static void ev_trig(unsigned id, uint32_t trig)
{
	uint32_t v = readl(PWRMGR_EVENT(id)) & ~EV_BOTH;
	writel(v | (trig & EV_BOTH), PWRMGR_EVENT(id));
}

static void ev_set(unsigned id, bool on)
{
	uint32_t v = readl(PWRMGR_EVENT(id));
	writel(on ? v | EV_ACTIVE : v & ~EV_ACTIVE, PWRMGR_EVENT(id));
}

/* Clear active bits across all real event slots, skipping dummy gaps
 * at 37, 38 and 110 and the modem's voltage request at 109, as the
 * vendor does. With clear_triggers, zeroes the entire slot. */
static void clear_range(unsigned from, unsigned to, bool clear_triggers)
{
	for (unsigned id = from; id <= to; id++) {
		if (clear_triggers) {
			writel(0, PWRMGR_EVENT(id));
		} else {
			uint32_t v = readl(PWRMGR_EVENT(id));
			if (v & EV_ACTIVE)
				writel(v & ~EV_ACTIVE, PWRMGR_EVENT(id));
		}
	}
}

static void clear_hw_events(bool clear_triggers, bool include_sw)
{
	clear_range(0, 36, clear_triggers);
	clear_range(39, 108, clear_triggers);
	clear_range(111, include_sw ? 119 : 116, clear_triggers);
}

static int gpio_slot(unsigned pin)
{
	for (unsigned i = 0; i < ARRAY_SIZE(gpio_a_map); i++)
		if (gpio_a_map[i].gpio == pin)
			return (int)i;
	return -1;
}

/* What needs PLL1's 8-phase output on this chip revision, by the
 * vendor's clock dependencies: the multimedia block and the SDIO clocks
 * the eMMC runs on. */
static uint32_t pll1_8ph_users = PLL1_8PH_EMMC;

static void pll1_8ph_apply(void)
{
	uint32_t v = readl(ROOT_PLL1CTRL0);
	if (!pll1_8ph_users) {
		writel(v & ~PLL1_8PHASE_EN, ROOT_PLL1CTRL0);
		return;
	}
	for (unsigned i = 0; i < 1000 && !(readl(ROOT_PLL1CTRL0) & PLL1_8PHASE_EN); i++)
		writel(v | PLL1_8PHASE_EN, ROOT_PLL1CTRL0);
}

void pll1_8phase(uint32_t user, bool on)
{
	uint32_t was = pll1_8ph_users;
	pll1_8ph_users = on ? was | user : was & ~user;
	if (!pwrmgr_ready || !was == !pll1_8ph_users)
		return;
	ccu_unlock(ROOT_CCU_BASE);
	pll1_8ph_apply();
	ccu_lock(ROOT_CCU_BASE);
}

static void var500m_override(bool on)
{
	ccu_unlock(ROOT_CCU_BASE);
	uint32_t v = readl(ROOT_VARVDD_CLKEN);
	writel(on ? v | VAR_500M_SW_EN : v & ~VAR_500M_SW_EN, ROOT_VARVDD_CLKEN);
	ccu_lock(ROOT_CCU_BASE);
}

static bool poll_clear(uint32_t reg, uint32_t mask)
{
	for (unsigned i = 0; i < 100000; i++)
		if (!(readl(reg) & mask))
			return true;
	return false;
}

static void mm_ccu_save(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(mm_save_offs); i++)
		mm_regs[i] = readl(MM_CCU_BASE + mm_save_offs[i]);
	mm_saved = true;
}

static bool mm_ccu_restore(void)
{
	if (!mm_saved)
		return true;
	ccu_unlock(MM_CCU_BASE);
	writel(LVM_STOP, MM_LVM_EN);
	bool ok = poll_clear(MM_LVM_EN, LVM_STOP);
	for (unsigned i = 0; i < ARRAY_SIZE(mm_save_offs); i++) {
		uint16_t off = mm_save_offs[i];
		uint32_t v = mm_regs[i];
		/* Keep display gates off until link_up enables them. */
		if (off == 0x280 || off == 0x284 || off == 0x29c)
			v &= ~BIT(0);
		writel(v, MM_CCU_BASE + off);
	}
	writel(readl(MM_POLICY_CTL) | POLICY_GO | POLICY_GO_ATL, MM_POLICY_CTL);
	ok &= poll_clear(MM_POLICY_CTL, POLICY_GO);
	ccu_lock(MM_CCU_BASE);
	return ok;
}

/* The island counts its powered time once it is up. */
static bool mm_island_up(void)
{
	uint32_t start = readl(PWRMGR_MM_ON_COUNTER) & PI_COUNTER_MASK;
	for (unsigned i = 0; i < 1000; i++) {
		if ((readl(PWRMGR_MM_ON_COUNTER) & PI_COUNTER_MASK) != start)
			return true;
		delay_us(1);
	}
	return false;
}

/* A failed power-up keeps the island on and the last good snapshot, so a
 * later power-down does not save a half-restored manager over it. */
bool pwrmgr_mm_active(bool on)
{
	if (on == mm_on && (mm_good || !on))
		return mm_good;
	if (!pwrmgr_ready) {
		mm_on = on;
		return true;
	}
	if (on) {
		mm_on = true;
		pll1_8phase(PLL1_8PH_MM, true);
		var500m_override(true);
		set_policy(OFF_SW0, PI_MM, PM_DFS, true, false);
		dsb();
		mm_good = mm_island_up() && mm_ccu_restore();
		if (!mm_good)
			log_printf("sleep: mm island restore failed\n");
		else if (!mm_volt)
			mm_volt = ccu_freq_volt(MM_CCU_BASE);
		return mm_good;
	}
	if (!mm_good)
		return false;
	mm_on = false;
	mm_ccu_save();
	set_policy(OFF_SW0, PI_MM, PM_OFF, true, false);
	dsb();
	var500m_override(false);
	pll1_8phase(PLL1_8PH_MM, false);
	return true;
}

/* Each core's floor is 1 at boot. The vendor kernel lowers only the
 * AP's; the modem's and DSP's read 0 on AsteroidOS but were only
 * measured with the modem parked. */
static bool memc_min_pwr(uint32_t reg, uint32_t pending)
{
	writel(readl(reg) & ~3u, reg);
	for (unsigned i = 0; i < 10000 && readl(MEMC_PWR_PENDING) & pending; i++)
		delay_us(1);
	if (!(readl(MEMC_PWR_PENDING) & pending))
		return true;
	log_printf("sleep: memc floor %08lx stays pending, %08lx\n", reg, readl(MEMC_PWR_PENDING));
	return false;
}

/* Active and wake policies for all six islands, and the events that
 * wake them. */
static void pwrmgr_events_init(void)
{
	clear_hw_events(true, true);

	/* Let the hardware sequencer drive PC1/PC2 and software toggle PC3;
	 * keep PC0 tied to CLKREQ override high when clocks are requested. */
	uint32_t pc = readl(PWRMGR_PC_PIN_OVERRIDE);
	pc = (pc & ~PC_OVR_CLEAR) | PC0_CLKREQ_OVR_EN | PC0_CLKREQ_OVR_VAL;
	writel(pc, PWRMGR_PC_PIN_OVERRIDE);

	/* Route hub/slave/core timers to COMMON_TIMER wake events. */
	writel(readl(CHIPREG_PERIPH_SPARE_CTRL1) | TIMER_WU_EVENT_SEL, CHIPREG_PERIPH_SPARE_CTRL1);

	set_event_policies(OFF_SW0, PM_RET, PM_DFS, PM_DFS, PM_DFS, PM_DFS,
			   mm_on ? PM_DFS : PM_OFF);
	ev_trig(EV_SW0, EV_BOTH);
	set_event_policies(OFF_SW1, PM_RET, PM_OFF, PM_RET, PM_RET, PM_RET, PM_OFF);
	set_event_policies(OFF_SW2, PM_RET, PM_DFS, PM_POLICY_6, PM_POLICY_6, PM_POLICY_6, PM_OFF);
	ev_trig(EV_SW2, EV_BOTH);
	set_event_policies(OFF_MODEM_VREQ, PM_DFS, PM_OFF, PM_RET, PM_POLICY_6, PM_POLICY_6,
			   PM_OFF);

	static const struct {
		uint8_t ev;
		uint16_t off;
		uint8_t trig;
	} wakes[] = {
		{ EV_INT_TO_AC, OFF_INT_TO_AC, EV_POS }, { EV_TIMER0, OFF_TIMER0, EV_POS },
		{ EV_TIMER1, OFF_TIMER1, EV_POS },       { EV_TIMER2, OFF_TIMER2, EV_POS },
		{ EV_TIMER3, OFF_TIMER3, EV_POS },       { EV_TIMER4, OFF_TIMER4, EV_POS },
		{ EV_UB2RX, OFF_UB2RX, EV_NEG },
	};

	for (unsigned i = 0; i < ARRAY_SIZE(wakes); i++) {
		set_event_policies(wakes[i].off, PM_RET, PM_DFS, PM_DFS, PM_DFS, PM_DFS, PM_OFF);
		ev_trig(wakes[i].ev, wakes[i].trig);
	}
	/* All GPIOxx_A_EVENT pins share one policy word. */
	set_event_policies(OFF_GPIO_A, PM_RET, PM_DFS, PM_DFS, PM_DFS, PM_DFS, PM_OFF);

	if (board && board->touch_pins.mpm) {
		int idx = gpio_slot(board->touch_pins.mpm);
		if (idx >= 0)
			gpio_trig[idx] = touch_wakes ? EV_NEG : 0;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(gpio_a_map); i++)
		if (gpio_trig[i])
			ev_trig(gpio_a_map[i].ev, gpio_trig[i]);

	ev_set(EV_SW2, true);
	ev_set(EV_SW0, true);
}

bool cpu_idle_init(void)
{
	/* Java A1 MM errata: keep PLL1 8-phase enabled and VAR500M held while
	 * MM is active; clear the 8-phase deglitch enable bit. */
	ccu_unlock(ROOT_CCU_BASE);
	if (mm_on)
		pll1_8ph_users |= PLL1_8PH_MM;
	pll1_8ph_apply();
	writel(readl(ROOT_PLL1CTRL3) & ~PLL1_8PHASE_DEGLITCH, ROOT_PLL1CTRL3);
	if (mm_on)
		writel(readl(ROOT_VARVDD_CLKEN) | VAR_500M_SW_EN, ROOT_VARVDD_CLKEN);
	else
		writel(readl(ROOT_VARVDD_CLKEN) & ~VAR_500M_SW_EN, ROOT_VARVDD_CLKEN);
	ccu_lock(ROOT_CCU_BASE);

	pwrmgr_events_init();
	memc_ap_low = memc_min_pwr(MEMC_APPS_MIN_PWR, MEMC_APPS_MIN_PENDING);
	enum modem_state modem = modem_boot();
	bool modem_parked = modem == MODEM_PARKED;
	if (memc_ap_low && (modem_parked || modem == MODEM_OFF) &&
	    memc_min_pwr(MEMC_MODEM_MIN_PWR, MEMC_MODEM_MIN_PENDING))
		memc_min_pwr(MEMC_DSP_MIN_PWR, MEMC_DSP_MIN_PENDING);
	/* Unless the modem runs, its voltage request never drops: left
	 * armed, this event would hold both hubs at policy 6. */
	writel(modem == MODEM_RUNNING ? EV_POS : 0, PWRMGR_EVENT(EV_MODEM_VREQ));
	writel(readl(PWRMGR_MM_ON_COUNTER) | PI_COUNTER_EN, PWRMGR_MM_ON_COUNTER);

	/* Release u-boot's wakeup overrides, the modem's only once it is
	 * parked, so islands follow event policies, keep ARM dormant
	 * disabled, ignore JTAG DAP wake requests, and clear POWER_OK_MASK
	 * for the MM shutdown erratum. */
	uint32_t st = readl(PWRMGR_PI_DEFAULT_STATE);
	st &= ~(PI_OVR_ALL | POWER_OK_MASK | (modem_parked ? PI_OVR_MODEM : 0));
	st |= ARM_CORE_DORMANT_DISABLE | IGNORE_DAP_POWERUPREQ;
	writel(st, PWRMGR_PI_DEFAULT_STATE);
	dsb();
	if (modem_parked) {
		delay_us(100);
		log_printf("sleep: modem parked, voltage %08lx\n", readl(PWRMGR_PI_VOLTAGE_ACTUAL));
	}

	pwrmgr_ready = true;
	cpu_clock_freq_volt();
	ccu_freq_volt(KHUB_CCU_BASE);
	ccu_freq_volt(KHUBAON_CCU_BASE);
	ccu_freq_volt(KPS_CCU_BASE);
	ccu_freq_volt(KPM_CCU_BASE);
	if (mm_on && mm_good)
		mm_volt = ccu_freq_volt(MM_CCU_BASE);
	cpu_clock_policy_sync();
	log_printf("sleep: pwrmgr ready, state %08lx\n", readl(PWRMGR_PI_DEFAULT_STATE));
	return true;
}

void cpu_idle_modem_parked(void)
{
	if (memc_ap_low && memc_min_pwr(MEMC_MODEM_MIN_PWR, MEMC_MODEM_MIN_PENDING))
		memc_min_pwr(MEMC_DSP_MIN_PWR, MEMC_DSP_MIN_PENDING);
	writel(0, PWRMGR_EVENT(EV_MODEM_VREQ));
	writel(readl(PWRMGR_PI_DEFAULT_STATE) & ~(PI_OVR_ALL | PI_OVR_MODEM),
	       PWRMGR_PI_DEFAULT_STATE);
	dsb();
}

/* With interrupts masked, an event posted before this point is seen
 * here and one posted after it ends the wait: wfi returns for a masked
 * interrupt, and it is taken on unmasking. */
void cpu_idle(bool deep)
{
	__asm__ volatile("cpsid i" ::: "memory");
	if (!sched_pending())
		enter_wfi();
	__asm__ volatile("cpsie i" ::: "memory");
}

void cpu_idle_limit(enum idle_level level)
{
}

void wake_pin(unsigned pin, bool on, bool high)
{
	int idx = gpio_slot(pin);
	if (idx < 0)
		return;
	uint8_t trig = on ? (high ? EV_POS : EV_NEG) : 0;
	gpio_trig[idx] = trig;
	if (pwrmgr_ready) {
		ev_trig(gpio_a_map[idx].ev, trig);
		if (!on)
			ev_set(gpio_a_map[idx].ev, false);
	}
}

void wake_pin_falling(unsigned pin, bool on)
{
	wake_pin(pin, on, false);
}

void wake_pin_touch(bool on)
{
	touch_wakes = on;
	if (board && board->touch_pins.mpm)
		wake_pin_falling(board->touch_pins.mpm, on);
}

void cpu_idle_stats(uint32_t *collapses, uint32_t *cluster_collapses, uint32_t *bailouts)
{
	*collapses = *cluster_collapses = *bailouts = 0;
}
