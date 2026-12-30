/* Idle and the Kona power manager. Idle is a wait for an interrupt,
 * with the power manager set up to follow its event policies: the
 * multimedia island is power-gated around the display link resting,
 * with its CCU registers saved across shutdown, and the wake pins and
 * timers are events.
 *
 * The ARM island only powers down through full dormant, the vendor's
 * way and the deepest idle level here: every core hands itself to the
 * CDC, the last one tells the boot ROM's secure side, and an interrupt
 * brings them all back through the ROM to dormant_entry, with the
 * island's clock manager and interrupt controller to set up again. It
 * is the default 30 s after boot, under the secure side's watchdog. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/mmu.h"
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
/* The root manager's profiler, set to count at 3.25 MHz while the root
 * clock runs. */
#define ROOT_PROF_CTRL  (ROOT_CCU_BASE + 0xe90u)
#define ROOT_PROF_SEL3  (ROOT_CCU_BASE + 0xe9cu)
#define ROOT_PROF_SEL4  (ROOT_CCU_BASE + 0xea0u)
#define ROOT_PROF_COUNT (ROOT_CCU_BASE + 0xea4u)
#define PROF_ROOT_ON    (5u << 4)
#define PROF_START      BIT(0)
#define PROF_SEL3_ALL   0x7ffffu
#define PROF_COUNT_MASK 0x3fffffffu
#define PROF_WRAP_US    330000000u

#define MM_POLICY_CTL (MM_CCU_BASE + 0x00cu)
#define MM_LVM_EN     (MM_CCU_BASE + 0x034u)
#define POLICY_GO     BIT(0)
#define POLICY_GO_ATL BIT(2)
#define LVM_STOP      BIT(0)

#define CHIPREG_BOOT_2ND_ADDR (CHIPREG_BASE + 0x178u)
#define GICD_SGIR             (GICD_BASE + 0xf00u)
#define SGI_SECONDARIES       (BIT(17) | BIT(18) | BIT(19))

/* The cores' dormant controller: a command register and a state per
 * core, one bit set, and what the cluster's power sequence does in
 * each state. */
#define CDC_CMD(cpu)          (CDC_BASE + 4u * (cpu))
#define CDC_STATUS(cpu)       (CDC_BASE + 0x10u + 4u * (cpu))
#define CDC_CONFIG            (CDC_BASE + 0x20u)
#define CDC_ISOLATION_STATES  (CDC_BASE + 0x30u)
#define CDC_RESET_STATES      (CDC_BASE + 0x34u)
#define CDC_BUSY_STATES       (CDC_BASE + 0x3cu)
#define CDC_RESET_COUNTERS    (CDC_BASE + 0x40u)
#define CD_RESET_TIMER        0xfu
#define CDC_SWITCH_COUNTERS   (CDC_BASE + 0x44u)
#define SWITCH_TIMERS         0xffffu
#define SWITCH_TIMERS_VENDOR  0x0c0cu
#define CDC_IDLE_OVERRIDE     (CDC_BASE + 0x48u)
#define IS_IDLE_OVERRIDE      0xffffu
#define IS_IDLE_ENTERING      0x1c0u
#define IS_IDLE_RUNNING       0x180u
#define WAIT_IDLE_TIMEOUT     (0x1fu << 27)
#define WAIT_IDLE_VENDOR      (0xfu << 27)
#define CDC_POWER_STATUS      (CDC_BASE + 0x4cu)
#define CDC_DEBUG_BUS_SELECT  (CDC_BASE + 0x50u)
#define CDC_FSM_CONTROL       (CDC_BASE + 0x54u)
#define FSM_CLR_TIMEOUT_INT   BIT(0)
#define FSM_CLR_ALL           0xfu
#define CDC_MASTER_CLK_GATING (CDC_BASE + 0x58u)

enum {
	CDC_RED = 1,
	CDC_REDCAN,
	CDC_CDCE,
	CDC_FDCE,
	CDC_MDEC,
	CDC_SDEC,
};

#define ST_POR              BIT(0)
#define ST_RESFDM           BIT(1)
#define ST_RESFDWAIT        BIT(2)
#define ST_RESFDS           BIT(3)
#define ST_RUN              BIT(4)
#define ST_NRFD             BIT(5)
#define ST_RFD              BIT(6)
#define ST_CENE             BIT(7)
#define ST_RFDLC            BIT(8)
#define ST_RESCDWAIT        BIT(9)
#define ST_RESCD            BIT(10)
#define ST_CEOK             BIT(11)
#define ST_FDCEOK           BIT(12)
#define ST_RESFDM_SHORT     BIT(13)
#define ST_POK_STRONG       BIT(14)
#define ST_POK_WEAK         BIT(15)
#define ST_RESFDS_SHORT     BIT(16)
#define ST_RESERVED         BIT(17)
#define ST_CLAMP            BIT(18)
#define ST_CLUSTER_WAIT     BIT(19)
#define ST_CLUSTER_DORMANT  BIT(20)
#define ST_CORE_DORMANT     BIT(21)
#define ST_RESFD_SHORT_WAIT BIT(22)
#define ST_RESET_IN \
	(ST_POR | ST_RESCDWAIT | ST_POK_STRONG | ST_POK_WEAK | ST_CLUSTER_DORMANT | ST_CORE_DORMANT)
#define ST_ISOLATED_IN (ST_RESET_IN | ST_RESERVED | ST_CLAMP | ST_CLUSTER_WAIT)
#define ST_BUSY_IN                                                                             \
	(ST_RFD | ST_CENE | ST_RFDLC | ST_CEOK | ST_FDCEOK | ST_RESFDM_SHORT | ST_POK_STRONG | \
	 ST_POK_WEAK | ST_RESFDS_SHORT | ST_CLAMP | ST_CLUSTER_WAIT | ST_CLUSTER_DORMANT |     \
	 ST_RESFD_SHORT_WAIT)
#define ST_RESUME_WAIT  (ST_RESFDWAIT | ST_RESCDWAIT | ST_RESFD_SHORT_WAIT)
#define ST_RESUME_SLAVE (ST_RESFDS | ST_RESCD | ST_RESFDS_SHORT)

/* What the island is to do at the next wait, for the CDC and, in the
 * spare register, for the boot ROM, which tells a wake from a power-on
 * by it. */
#define CHIPREG_PERIPH_SPARE_CTRL2 (CHIPREG_BASE + 0x38u)
#define SPARE_PWRCTL               (3u << 4)
#define PWR_NORMAL                 0u
#define PWR_DORMANT_L2_ON          2u

#define KPROC_LVM_EN     (KPROC_CCU_BASE + 0x034u)
#define KPROC_POLICY_CTL (KPROC_CCU_BASE + 0x00cu)

/* The secure side's services, and where it keeps its place in the log
 * page it is given. */
#define SSAPI_SEC_WDT_DISABLE  0x01000008u
#define SSAPI_SEC_WDT_PAT      0x01000009u
#define SSAPI_SEC_WDT_ACTIVATE 0x0100000au
#define SEC_EXIT_NORMAL        1u
#define SEC_LOG_INDEX          (SEC_BUFFER_BASE + SEC_API_PARAMS + 12u)
/* Patted on the first wake 10 s after the last pat, so with the battery
 * poll, and at the latest after 30 s; it bites after about 80 s. */
#define GUARD_EARLY_MS 10000u
#define GUARD_PAT_MS   30000u
/* Full dormant by default from then on, as late as a level typed at the
 * console after boot would come. */
#define SETTLE_MS 30000u
/* Which interrupts raise COMMON_INT_TO_AC, write-only set and clear. */
#define CHIPREG_INT_ENABLE_SET(n) (CHIPREG_BASE + 0x84u + 4u * (n))
#define CHIPREG_INT_ENABLE_CLR(n) (CHIPREG_BASE + 0xa0u + 4u * (n))
#define GICD_ISENABLER(n)         (GICD_BASE + 0x100u + 4u * (n))
#define GICD_ISPENDR(n)           (GICD_BASE + 0x200u + 4u * (n))
#define GIC_SPI_WORDS             7u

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
	uint8_t event;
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

/* The processor's CCU registers lost in full dormant, in the vendor's
 * order of writing them back. */
static const uint16_t kproc_save_offs[] = {
	0xa08, 0xa0c, 0xa10, 0xa14, 0xa18, 0xa1c, 0xa20, 0xa24, 0xa28, 0xa2c, 0xa30,
	0xa34, 0xa38, 0x010, 0x014, 0x018, 0x01c, 0x020, 0x024, 0x038, 0x03c, 0x040,
	0x044, 0x210, 0x400, 0x404, 0xe10, 0xc00, 0xc04, 0xc08, 0xc0c, 0xc10, 0xc14,
	0xc18, 0xc1c, 0xc20, 0xc24, 0xe20, 0xe24, 0xe40, 0xe64, 0xec0, 0x008, 0xec4,
};

static bool memc_ap_low;
#define MM_USER_DISPLAY BIT(0)
#define MM_USER_V3D     BIT(1)
static uint32_t mm_users = MM_USER_DISPLAY;
static bool pwrmgr_ready, mm_on = true, mm_saved, mm_good = true, mm_volt, touch_wakes = true;
/* A plain wait until full dormant is chosen. */
static enum idle_level idle_limit = IDLE_WFI;
static uint8_t gpio_trig[ARRAY_SIZE(gpio_a_map)];
static uint32_t mm_regs[ARRAY_SIZE(mm_save_offs)];
static uint32_t bailouts;
/* Deep idle time and the root clock's on count in it, since the last
 * cpu_idle_take_root_share. */
static uint64_t deep_us, root_counts;

/* Full dormant: how each try ended. A try that gets no further than
 * the CDC's answer waits in plain WFI instead. */
static struct {
	uint32_t tries, full, shallow, slave; /* through the ROM: cluster off, core reset only */
	uint32_t awake, refused;              /* the wait ended at once; the secure side's no */
	uint32_t nrfd, not_last, cene, state; /* the CDC's no */
	uint32_t kicks, rescued;              /* rescued: last core only once kicked */
	uint32_t last;                        /* the CDC state or exit code behind the last no */
} dormant_stats;

static uint32_t kproc_regs[ARRAY_SIZE(kproc_save_offs)], cdc_config, cdc_debug_bus;
/* Times cores 1-3 are woken to go dormant again before core 0 gives up
 * on being the last one, per wait. */
#define KICKS 16u
static unsigned kicks_left;
static bool dormant_set_up, dormant_logged, idle_chosen;
static bool guard_armed;
static uint32_t guard_exit;
static bool guard_run(uint32_t now);
static struct sched_task guard_task = { .name = "idle guard", .run = guard_run };
static struct sched_task guard_early = { .name = "guard early", .run = guard_run, .lazy = true };
static bool settle_run(uint32_t now);
static struct sched_task settle_task = { .name = "idle settle", .run = settle_run, .lazy = true };

/* Padded like the vendor's, which does not say what for. */
#define PAD ".rept 32\n mov r0, r0\n .endr\n"

static void __attribute__((noinline, target("arm"))) enter_wfi(void)
{
	__asm__ volatile(PAD "dmb\n wfi\n dmb\n" PAD ::: "memory");
}

static void irq_mask_all(void)
{
	__asm__ volatile("cpsid i" ::: "memory");
}

static void irq_unmask_all(void)
{
	__asm__ volatile("cpsie i" ::: "memory");
}

/* Cores 1-3 are left in the boot ROM's pen. Released one at a time
 * like the vendor's secondary boot, each tells the CDC it is running,
 * counts itself here with its caches off and stays in WFI, see
 * dormant.S. Their rows: times parked, woken for nothing, sent dormant,
 * and whether the core gave up listening. They read secondary_ctl from
 * memory, a line of its own that only core 0 writes. */
volatile uint32_t secondary_parked[16] __attribute__((aligned(64)));
volatile uint32_t secondary_ctl[16] __attribute__((aligned(64)));
static bool parking_done, all_parked;

static bool park_secondaries(void)
{
	if (parking_done)
		return all_parked;
	parking_done = true;
	all_parked = true;
	uint32_t entry = (uint32_t)(uintptr_t)secondary_park & ~3u;
	dcache_clean_invalidate_range((const void *)secondary_parked, sizeof secondary_parked);
	dcache_clean_range((const void *)secondary_ctl, sizeof secondary_ctl);
	for (unsigned cpu = 1; cpu < 4; cpu++) {
		writel(entry | cpu, CHIPREG_BOOT_2ND_ADDR);
		dsb();
		__asm__ volatile("sev" ::: "memory");
		writel(BIT(16 + cpu), GICD_SGIR);
		bool seen = false;
		for (unsigned i = 0; i < 1000 && !seen; i++) {
			dcache_invalidate_range((const void *)secondary_parked,
						sizeof secondary_parked);
			seen = secondary_parked[cpu] != 0;
			if (!seen)
				delay_us(10);
		}
		all_parked &= seen;
		log_printf("sleep: core %u %s, cdc %08lx\n", cpu, seen ? "parked" : "not released",
			   readl(CDC_STATUS(cpu)));
	}
	writel(0, CHIPREG_BOOT_2ND_ADDR);
	return all_parked;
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

static bool ev_active(unsigned id)
{
	return (readl(PWRMGR_EVENT(id)) & EV_ACTIVE) != 0;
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

static void root_prof_start(void)
{
	writel(PROF_SEL3_ALL, ROOT_PROF_SEL3);
	writel(0, ROOT_PROF_SEL4);
	writel(PROF_ROOT_ON, ROOT_PROF_CTRL);
	writel(PROF_ROOT_ON | PROF_START, ROOT_PROF_CTRL);
}

static int gpio_slot(unsigned pin)
{
	for (unsigned i = 0; i < ARRAY_SIZE(gpio_a_map); i++)
		if (gpio_a_map[i].gpio == pin)
			return (int)i;
	return -1;
}

static bool gic_spi_pending(void)
{
	for (unsigned i = 1; i <= GIC_SPI_WORDS; i++)
		if (readl(GICD_ISENABLER(i)) & readl(GICD_ISPENDR(i)))
			return true;
	return false;
}

/* Only enabled interrupts may wake the core, as the vendor maps them
 * before each dormant entry; a pending disabled one would end every
 * wait at once. */
static void map_wake_interrupts(void)
{
	for (unsigned i = 0; i < GIC_SPI_WORDS; i++) {
		uint32_t on = readl(GICD_ISENABLER(i + 1));
		writel(~0u, CHIPREG_INT_ENABLE_CLR(i));
		writel(on, CHIPREG_INT_ENABLE_SET(i));
	}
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
static bool mm_set_active(bool on)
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

static bool mm_user(uint32_t user, bool on)
{
	if (on) {
		mm_users |= user;
		if (!mm_set_active(true)) {
			mm_users &= ~user;
			return false;
		}
		return true;
	}
	mm_users &= ~user;
	if (!mm_users)
		return mm_set_active(false);
	return true;
}

bool pwrmgr_set_mm_active(bool active)
{
	return mm_user(MM_USER_DISPLAY, active);
}

bool pwrmgr_set_mm_v3d(bool active)
{
	return mm_user(MM_USER_V3D, active);
}

static void spare_power_status(uint32_t mode)
{
	uint32_t v = readl(CHIPREG_PERIPH_SPARE_CTRL2) & ~SPARE_PWRCTL;
	writel(v | mode << 4, CHIPREG_PERIPH_SPARE_CTRL2);
}

static void cdc_idle_override(uint32_t mask, uint32_t val)
{
	writel((readl(CDC_IDLE_OVERRIDE) & ~mask) | val, CDC_IDLE_OVERRIDE);
}

static void cdc_master_clk_gating(bool on)
{
	uint32_t v = readl(CDC_MASTER_CLK_GATING);
	writel(on ? v | 1u : v & ~1u, CDC_MASTER_CLK_GATING);
}

static uint32_t cdc_command(uint32_t cmd)
{
	writel(cmd, CDC_CMD(0));
	return readl(CDC_STATUS(0));
}

/* What the power sequence does in which state, as the vendor sets it
 * at start-up and again after each exit from full dormant. */
static void cdc_sequence_setup(void)
{
	writel(readl(CDC_RESET_COUNTERS) & ~CD_RESET_TIMER, CDC_RESET_COUNTERS);
	writel(ST_RESET_IN, CDC_RESET_STATES);
	writel(ST_ISOLATED_IN, CDC_ISOLATION_STATES);
	writel(ST_BUSY_IN, CDC_BUSY_STATES);
	writel((readl(CDC_SWITCH_COUNTERS) & ~SWITCH_TIMERS) | SWITCH_TIMERS_VENDOR,
	       CDC_SWITCH_COUNTERS);
}

/* Each core's floor is 1 at boot. The vendor kernel lowers only the
 * AP's; the modem's and DSP's read 0 on AsteroidOS but were only
 * measured with the modem parked. */
static bool memc_min_pwr(uint32_t reg, uint32_t pending)
{
	writel(readl(reg) & ~3u, reg);
	if (reg_wait(MEMC_PWR_PENDING, pending, 0, 10000))
		return true;
	log_printf("sleep: memc floor %08lx stays pending, %08lx\n", reg, readl(MEMC_PWR_PENDING));
	return false;
}

static void kproc_save(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(kproc_save_offs); i++)
		kproc_regs[i] = readl(KPROC_CCU_BASE + kproc_save_offs[i]);
}

static bool kproc_restore(void)
{
	ccu_unlock(KPROC_CCU_BASE);
	writel(readl(KPROC_LVM_EN) | LVM_STOP, KPROC_LVM_EN);
	if (!poll_clear(KPROC_LVM_EN, LVM_STOP)) {
		ccu_lock(KPROC_CCU_BASE);
		return false;
	}
	bool ok = true;
	for (unsigned i = 0; i < ARRAY_SIZE(kproc_save_offs); i++)
		writel(kproc_regs[i], KPROC_CCU_BASE + kproc_save_offs[i]);
	writel(POLICY_GO | POLICY_GO_ATL, KPROC_POLICY_CTL);
	ok &= poll_clear(KPROC_POLICY_CTL, POLICY_GO);
	ccu_lock(KPROC_CCU_BASE);
	return ok;
}

/* One that the CDC still counts as up keeps core 0 from being the last
 * core. In the wait it only needs waking; back in the ROM's pen after a
 * reset it is released as at boot. */
static void secondaries_wake(void)
{
	for (unsigned cpu = 1; cpu < 4; cpu++) {
		uint32_t st = readl(CDC_STATUS(cpu));
		if (st & (ST_CEOK | ST_CORE_DORMANT))
			continue;
		if (st & ST_POR) {
			writel(((uint32_t)(uintptr_t)dormant_entry & ~3u) | cpu,
			       CHIPREG_BOOT_2ND_ADDR);
			dsb();
			__asm__ volatile("sev" ::: "memory");
		}
		writel(BIT(16 + cpu), GICD_SGIR);
	}
}

static bool secondaries_kick(void)
{
	if (kicks_left == 0)
		return false;
	kicks_left--;
	dormant_stats.kicks++;
	secondaries_wake();
	for (unsigned i = 0; i < 100; i++) {
		if (readl(CDC_STATUS(1)) & readl(CDC_STATUS(2)) & readl(CDC_STATUS(3)) &
		    ST_CORE_DORMANT)
			break;
		delay_us(10);
	}
	return true;
}

static void secondaries_dormant(bool on)
{
	secondary_ctl[0] = on;
	dcache_clean_range((const void *)secondary_ctl, sizeof secondary_ctl);
	writel(SGI_SECONDARIES, GICD_SGIR);
}

/* Its arguments, none for these, are read from memory the boot ROM
 * also uses on a dormant exit. */
static uint32_t sec_call_clean(uint32_t service)
{
	for (unsigned i = 0; i < 4; i++)
		writel(0, SEC_BOUNCE_BASE + 4u * i);
	return sec_call(service, &guard_exit);
}

/* The secure side's watchdog, the only one this world can reach: armed
 * with full dormant so that a hang in it ends in a reset with the log
 * kept. Its time is the secure side's own, over a minute by the
 * vendor's patting, and nothing says that stopping it works, so once
 * armed it is patted until the next reset. It bites through FIQ, which
 * is otherwise never taken. */
static bool guard_run(uint32_t now)
{
	sec_call_clean(SSAPI_SEC_WDT_PAT);
	sched_after(&guard_task, now, GUARD_PAT_MS);
	sched_after(&guard_early, now, GUARD_EARLY_MS);
	return false;
}

static bool guard_arm(void)
{
	static bool added;
	if (guard_armed)
		return true;
	if (!added)
		added = sched_add(&guard_task) && sched_add(&guard_early);
	if (!added) {
		log_printf("sleep: watchdog not armed, no room to pat it\n");
		return false;
	}
	uint32_t r = sec_call_clean(SSAPI_SEC_WDT_ACTIVATE);
	if (guard_exit != SEC_EXIT_NORMAL) {
		log_printf("sleep: watchdog not armed, secure side says %lx, exit %lx\n", r,
			   guard_exit);
		return false;
	}
	log_printf("sleep: watchdog armed, secure side says %lx, exit %lx\n", r, guard_exit);
	guard_armed = true;
	__asm__ volatile("cpsie f" ::: "memory");
	sched_after(&guard_task, time_ms(), GUARD_PAT_MS);
	sched_after(&guard_early, time_ms(), GUARD_EARLY_MS);
	return true;
}

void cpu_idle_reset(void)
{
	spare_power_status(PWR_NORMAL);
	if (guard_armed && !reboot_for_fault)
		sec_call_clean(SSAPI_SEC_WDT_DISABLE);
}

static void dormant_log(void)
{
	dcache_invalidate_range((const void *)secondary_parked, sizeof secondary_parked);
	log_printf(
		"sleep: dormant %lu tries: %lu full %lu shallow %lu slave, awake %lu, refused "
		"%lu; no: nrfd %lu not last %lu cene %lu state %lu, last %08lx, kicks %lu rescued "
		"%lu, futile %lu %lu %lu\n",
		dormant_stats.tries, dormant_stats.full, dormant_stats.shallow, dormant_stats.slave,
		dormant_stats.awake, dormant_stats.refused, dormant_stats.nrfd,
		dormant_stats.not_last, dormant_stats.cene, dormant_stats.state, dormant_stats.last,
		dormant_stats.kicks, dormant_stats.rescued, secondary_parked[5],
		secondary_parked[6], secondary_parked[7]);
}

static void dormant_stop(void)
{
	/* Plain waits from here on must not be taken as the last core's. */
	if (readl(CDC_STATUS(0)) & (ST_FDCEOK | ST_CEOK | ST_RFDLC | ST_CENE))
		cdc_command(CDC_REDCAN);
	writel(PWR_NORMAL, CDC_POWER_STATUS);
	cdc_idle_override(IS_IDLE_OVERRIDE, IS_IDLE_RUNNING);
	cdc_master_clk_gating(true);
	secondaries_dormant(false);
	spare_power_status(PWR_NORMAL);
	writel(readl(PWRMGR_PI_DEFAULT_STATE) | ARM_CORE_DORMANT_DISABLE, PWRMGR_PI_DEFAULT_STATE);
	dormant_log();
}

/* The first of cores 1-3 not parked and listening, 0 if none. */
static unsigned core_not_listening(void)
{
	dcache_invalidate_range((const void *)secondary_parked, sizeof secondary_parked);
	for (unsigned cpu = 1; cpu < 4; cpu++)
		if (!secondary_parked[cpu] || secondary_parked[12 + cpu])
			return cpu;
	return 0;
}

static bool dormant_start(void)
{
	unsigned cpu = core_not_listening();
	if (cpu) {
		log_printf("sleep: no dormant, core %u is not listening\n", cpu);
		return false;
	}
	kproc_save();
	log_printf("sleep: dormant set up, cdc %lx %lx %lx %lx, power %lx, spare %08lx, "
		   "islands %08lx\n",
		   readl(CDC_STATUS(0)), readl(CDC_STATUS(1)), readl(CDC_STATUS(2)),
		   readl(CDC_STATUS(3)), readl(CDC_POWER_STATUS), readl(CHIPREG_PERIPH_SPARE_CTRL2),
		   readl(PWRMGR_PI_DEFAULT_STATE));
	if (!(readl(CDC_STATUS(0)) & ST_RUN)) {
		log_printf("sleep: no dormant, core 0 is not running for the cdc\n");
		return false;
	}
	guard_arm();
	if (!dormant_set_up) {
		dormant_set_up = true;
		cdc_sequence_setup();
		cdc_master_clk_gating(true);
		for (uint32_t a = SEC_LOG_BASE; a < SEC_LOG_BASE + SEC_LOG_SIZE; a += 4)
			writel(0, a);
		writel(0, SEC_LOG_INDEX);
	}
	writel(readl(PWRMGR_PI_DEFAULT_STATE) & ~ARM_CORE_DORMANT_DISABLE, PWRMGR_PI_DEFAULT_STATE);
	kicks_left = KICKS;
	secondaries_dormant(true);
	return true;
}

/* The last core's request to the CDC, with the others woken to go
 * dormant again if they have not yet: true once it may power down. */
static bool cdc_handshake(void)
{
	uint32_t st = readl(CDC_STATUS(0));
	/* Left there by a wait that ended early, as the vendor leaves it:
	 * the next wait would power down anyway, so it goes on from there. */
	if (st & ST_FDCEOK)
		return true;
	if (!(st & (ST_RUN | ST_NRFD))) {
		dormant_stats.state++;
		dormant_stats.last = st;
		return false;
	}
	st = cdc_command(CDC_RED);
	bool kicked = false;
	if (st & ST_RFD) {
		cdc_command(CDC_REDCAN);
		kicked = secondaries_kick();
		if (kicked)
			st = cdc_command(CDC_RED);
	}
	if (st & ST_RFD) {
		cdc_command(CDC_REDCAN);
		dormant_stats.not_last++;
		return false;
	}
	if (kicked && st & ST_RFDLC)
		dormant_stats.rescued++;
	if (!(st & ST_RFDLC)) {
		if (st & ST_NRFD) {
			dormant_stats.nrfd++;
		} else {
			dormant_stats.state++;
			dormant_stats.last = st;
		}
		return false;
	}
	st = cdc_command(CDC_FDCE);
	if (!(st & ST_FDCEOK)) {
		if (st & (ST_CENE | ST_RFDLC))
			cdc_command(CDC_REDCAN);
		if (st & ST_CENE) {
			dormant_stats.cene++;
		} else {
			dormant_stats.state++;
			dormant_stats.last = st;
		}
		return false;
	}
	return true;
}

/* What the island loses and where the ROM is to come back to. */
static void dormant_prepare(void)
{
	extern uint32_t __mmu_l1[];
	uint32_t entry = (uint32_t)(uintptr_t)dormant_entry;
	cdc_master_clk_gating(false);
	cdc_idle_override(IS_IDLE_OVERRIDE, IS_IDLE_ENTERING);
	kproc_save();
	cdc_config = readl(CDC_CONFIG);
	cdc_debug_bus = readl(CDC_DEBUG_BUS_SELECT);
	gic_save();
	spare_power_status(PWR_DORMANT_L2_ON);
	writel(PWR_DORMANT_L2_ON, CDC_POWER_STATUS);
	map_wake_interrupts();
	writel(FSM_CLR_ALL, CDC_FSM_CONTROL);
	cdc_idle_override(WAIT_IDLE_TIMEOUT, WAIT_IDLE_VENDOR);
	writel(entry, SEC_BUFFER_BASE);
	writel(entry, SEC_BUFFER_BASE + 4u);
	writel(SEC_LOG_BASE, SEC_BUFFER_BASE + 8u);
	writel(SEC_BUFFER_BASE, SEC_BUFFER_BASE + SEC_API_PARAMS);
	writel(SEC_BUFFER_BASE + SEC_API_PARAMS, SEC_BUFFER_BASE + SEC_API_PARAMS + 4u);
	writel(PWR_DORMANT_L2_ON, SEC_BUFFER_BASE + SEC_API_PARAMS + 8u);
	dcache_clean_range(__mmu_l1, 4096 * sizeof(uint32_t));
}

/* Back through the ROM: as a slave, or with the cluster down for a
 * short or a full power-down. */
static void dormant_resume(void)
{
	uint32_t st = 0;
	for (unsigned i = 0; i < 100000; i++) {
		st = readl(CDC_STATUS(0));
		if (!(st & ST_RESUME_WAIT))
			break;
	}
	if (!(st & (ST_RESFDM | ST_RESFDM_SHORT | ST_RESUME_SLAVE))) {
		spare_power_status(PWR_NORMAL);
		log_printf("sleep: dormant woke in cdc state %08lx\n", st);
		reboot_fatal("dormant wake");
	}
	if (st & ST_RESUME_SLAVE) {
		dormant_stats.slave++;
		writel(CDC_SDEC, CDC_CMD(0));
	} else {
		if (st & ST_RESFDM_SHORT) {
			dormant_stats.shallow++;
			writel(FSM_CLR_TIMEOUT_INT, CDC_FSM_CONTROL);
		} else {
			dormant_stats.full++;
			if (!kproc_restore()) {
				spare_power_status(PWR_NORMAL);
				reboot_fatal("dormant clocks");
			}
			writel(cdc_config, CDC_CONFIG);
			writel(cdc_debug_bus, CDC_DEBUG_BUS_SELECT);
			gic_restore();
		}
		for (unsigned i = 0; i < GIC_SPI_WORDS; i++)
			writel(~0u, CHIPREG_INT_ENABLE_CLR(i));
		spare_power_status(PWR_NORMAL);
		writel(PWR_NORMAL, CDC_POWER_STATUS);
		cdc_sequence_setup();
		writel(CDC_MDEC, CDC_CMD(0));
		cdc_idle_override(IS_IDLE_OVERRIDE, IS_IDLE_RUNNING);
		cdc_master_clk_gating(true);
	}
	if (!dormant_logged) {
		dormant_logged = true;
		log_printf("sleep: first dormant wake, cdc was %08lx, is %08lx, rom log %lx: "
			   "%08lx %08lx\n",
			   st, readl(CDC_STATUS(0)), readl(SEC_LOG_INDEX), readl(SEC_LOG_BASE),
			   readl(SEC_LOG_BASE + 4u));
	}
}

/* True if the wait is over; false if nothing waited yet. */
static bool dormant_enter(void)
{
	dormant_stats.tries++;
	if (!cdc_handshake())
		return false;
	uint32_t ppis = gic_cpu_save();
	dormant_prepare();
	uint32_t r = dormant_suspend();
	if (r) {
		/* The vendor leaves the ROM's word for dormant standing here.
		 * Any other reset would then come back as a wake. */
		spare_power_status(PWR_NORMAL);
		if ((r & 0xffu) == 1) {
			dormant_stats.awake++;
			return true;
		}
		/* The CDC is past its last word and the vendor never gets
		 * here: start again rather than wait in that state. */
		dormant_stats.refused++;
		log_printf("sleep: dormant refused by the secure side, exit %08lx\n", r >> 8);
		dormant_log();
		reboot_fatal("dormant refused");
	}
	dormant_resume();
	gic_cpu_restore(ppis);
	/* Like the vendor's, where each core goes back to dormant on its
	 * own: ours give up while core 0 is still on its way out. */
	secondaries_wake();
	kicks_left = KICKS;
	return true;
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
		uint8_t event;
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
		ev_trig(wakes[i].event, wakes[i].trig);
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
			ev_trig(gpio_a_map[i].event, gpio_trig[i]);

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
	 * disabled until full dormant is chosen, ignore JTAG DAP wake
	 * requests, and clear POWER_OK_MASK for the MM shutdown erratum. */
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
	root_prof_start();
	cpu_clock_freq_volt();
	ccu_freq_volt(KHUB_CCU_BASE);
	ccu_freq_volt(KHUBAON_CCU_BASE);
	ccu_freq_volt(KPS_CCU_BASE);
	ccu_freq_volt(KPM_CCU_BASE);
	if (mm_on && mm_good)
		mm_volt = ccu_freq_volt(MM_CCU_BASE);
	cpu_clock_policy_sync();
	log_printf("sleep: pwrmgr ready, state %08lx\n", readl(PWRMGR_PI_DEFAULT_STATE));
	if (!park_secondaries())
		log_printf("sleep: no dormant by default, cores not parked\n");
	else if (sched_add(&settle_task))
		sched_at(&settle_task, SETTLE_MS);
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

static void record_gpio_wake(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(gpio_a_map); i++)
		if (gpio_trig[i] && ev_active(gpio_a_map[i].event)) {
			irq_last = IRQ_LAST_MPM + gpio_a_map[i].gpio;
			return;
		}
}

static bool core_override(void)
{
	static bool logged;
	uint32_t st = readl(PWRMGR_PI_DEFAULT_STATE);
	if (!(st & PI_OVR_ARM_CORE))
		return false;
	if (!logged)
		log_printf("sleep: wake overrides set, state %08lx, no dormant\n", st);
	logged = true;
	return true;
}

static void deep_policies(uint32_t pol)
{
	set_policy(OFF_SW0, PI_ARM_CORE, pol, true, false);
	set_policy(OFF_SW0, PI_ARM_SUBSYS, pol, true, false);
	set_policy(OFF_SW0, PI_HUB_SW, pol, true, false);
	set_policy(OFF_SW0, PI_HUB_AON, pol, true, false);
}

/* With interrupts masked, an event posted before this point is seen
 * here and one posted after it ends the wait: wfi returns for a masked
 * interrupt, and it is taken on unmasking. */
void cpu_idle(bool deep)
{
	irq_mask_all();
	if (!deep || !pwrmgr_ready || idle_limit < IDLE_CLUSTER) {
		if (!sched_has_pending())
			enter_wfi();
		irq_unmask_all();
		return;
	}
	if (sched_has_pending() || gic_spi_pending()) {
		irq_unmask_all();
		return;
	}
	map_wake_interrupts();
	clear_hw_events(false, false);
	dsb();
	if (sched_has_pending() || gic_spi_pending()) {
		irq_unmask_all();
		return;
	}

	deep_policies(PM_RET);
	dsb();
	uint32_t t0 = time_us(), prof0 = readl(ROOT_PROF_COUNT), full0 = dormant_stats.full;
	if (core_override() || !dormant_enter())
		enter_wfi();
	uint32_t us = time_us() - t0;
	if (us && us < PROF_WRAP_US) {
		deep_us += us;
		root_counts += (readl(ROOT_PROF_COUNT) - prof0) & PROF_COUNT_MASK;
	}
	if (dormant_stats.full == full0)
		bailouts++;
	if (!ev_active(EV_SW2))
		record_gpio_wake();

	ev_set(EV_SW2, true);
	deep_policies(PM_DFS);
	dsb();
	irq_unmask_all();
}

static void idle_set(enum idle_level level)
{
	if (level > IDLE_WFI && !park_secondaries())
		return;
	bool was = idle_limit >= IDLE_CLUSTER, now = level >= IDLE_CLUSTER;
	if (now && !was && !dormant_start())
		return;
	idle_limit = level;
	if (was && !now)
		dormant_stop();
}

/* Below cluster, a plain wait. */
void cpu_idle_limit(enum idle_level level)
{
	idle_chosen = true;
	idle_set(level > IDLE_CLUSTER ? IDLE_CLUSTER : level);
}

/* Unlike `idle cluster`, this stays at a plain wait when the watchdog
 * does not arm: nobody is at the console to see a hang. */
static bool settle_run(uint32_t now)
{
	char core[24];
	const char *why = NULL;
	unsigned cpu;
	if (idle_chosen) {
		why = "idle chosen at the console";
	} else if ((cpu = core_not_listening())) {
		snprintf(core, sizeof core, "core %u not listening", cpu);
		why = core;
	} else if (!(readl(CDC_STATUS(0)) & ST_RUN)) {
		why = "core 0 not running for the cdc";
	} else if (readl(PWRMGR_PI_DEFAULT_STATE) & PI_OVR_ARM_CORE) {
		why = "wake override set";
	} else if (!guard_arm()) {
		why = "watchdog not armed";
	} else {
		idle_set(IDLE_CLUSTER);
		if (idle_limit != IDLE_CLUSTER)
			why = "dormant not set up";
	}
	if (why)
		log_printf("sleep: no dormant by default, %s\n", why);
	else
		log_printf("sleep: dormant by default\n");
	return false;
}

void cpu_idle_status(say_fn say)
{
	static const char *const levels[] = { "wfi", "core", "gdhs", "cluster" };
	say("idle %s%s, cores %s, cpu %s, watchdog %s\n", levels[idle_limit],
	    idle_limit >= IDLE_CLUSTER ? " (full dormant)" : "", all_parked ? "parked" : "in rom",
	    cpu_clock_is_slow() ? "slow" : "fast", guard_armed ? "patted" : "not armed");
	say("dormant %lu tries: %lu full %lu shallow %lu slave, awake %lu, no %lu, cdc %lx %lx "
	    "%lx %lx\n",
	    dormant_stats.tries, dormant_stats.full, dormant_stats.shallow, dormant_stats.slave,
	    dormant_stats.awake,
	    dormant_stats.nrfd + dormant_stats.not_last + dormant_stats.cene + dormant_stats.state,
	    readl(CDC_STATUS(0)), readl(CDC_STATUS(1)), readl(CDC_STATUS(2)), readl(CDC_STATUS(3)));
}

void cpu_idle_clear_root_share(void)
{
	deep_us = root_counts = 0;
}

uint32_t cpu_idle_take_root_share(void)
{
	if (!deep_us) {
		root_counts = 0;
		return UINT32_MAX;
	}
	uint32_t tenths = (uint32_t)(root_counts * 4000u / (deep_us * 13u));
	cpu_idle_clear_root_share();
	return tenths;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	int idx = gpio_slot(pin);
	if (idx < 0)
		return;
	uint8_t trig = level == WAKE_PIN_HIGH ? EV_POS : level == WAKE_PIN_LOW ? EV_NEG : 0;
	gpio_trig[idx] = trig;
	if (pwrmgr_ready) {
		ev_trig(gpio_a_map[idx].event, trig);
		if (level == WAKE_PIN_OFF)
			ev_set(gpio_a_map[idx].event, false);
	}
}

void wake_pin_falling(unsigned pin, bool on)
{
	wake_pin_set(pin, on ? WAKE_PIN_LOW : WAKE_PIN_OFF);
}

void wake_pin_touch(bool on)
{
	touch_wakes = on;
	if (board && board->touch_pins.mpm)
		wake_pin_falling(board->touch_pins.mpm, on);
}

void cpu_idle_stats(uint32_t *c, uint32_t *cc, uint32_t *b)
{
	*c = 0;
	*cc = dormant_stats.full;
	*b = bailouts;
}
