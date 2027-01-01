/* Subsystem power managers (SAW2 v2.1). Each CPU has one that runs a
 * small command sequence when the CPU executes WFI; the L2 one controls
 * the cluster and the APC rail, and hands the cluster to the RPM so it
 * can turn off the crystal and lower the rails. The sequences are the
 * vendor's. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/mmu.h"
#include "soc/qcom/psci.h"
#include "sched.h"

#define IRQ_QTMR_FRAME0 (32 + 8)
#define IRQ_MPM_WAKE    (32 + 171)
#define APCS_IPC_MPM    BIT(1)
#define MPM_WRITE_US    100
#define VMPM            (chip->rpm_msg_ram + 0x1d0)
#define MPM_PIN_TOUCH   (board->touch_pins.mpm)
#define MPM_PIN_PMIC    (board->pmic_mpm)

#define SAW_ID           0x04
#define SAW_CFG          0x08
#define SAW_PMIC_STS     0x14
#define SAW_RST          0x18
#define SAW_VCTL         0x1c
#define SAW_SPM_CTL      0x30
#define SAW_SPM_DLY      0x34
#define SAW_PMIC_DATA(n) (0x40 + 4 * (n))
#define SAW_VERSION      0xfd0

#define SPM_CTL_EN         BIT(0)
#define SPM_CTL_ISAR       BIT(3)
#define SPM_CTL_START(off) ((uint32_t)(off) << 4)
#define SPM_CTL_PC_MODE    BIT(16)

/* clang-format off */
static const uint8_t cpu_seq[] = {
	/* clock gating, offset 0 */
	0x60, 0x03, 0x60, 0x0b, 0x0f,
	/* power collapse, offset 5 */
	0x20, 0x10, 0x80, 0x30, 0x90, 0x5b, 0x60, 0x03, 0x60, 0x3b,
	0x76, 0x76, 0x0b, 0x94, 0x5b, 0x80, 0x10, 0x26, 0x30, 0x0f,
};
/* clang-format on */

#define CPU_SEQ_CLOCK_GATING   0
#define CPU_SEQ_POWER_COLLAPSE 5

/* clang-format off */
static const uint8_t l2_seq_8026[] = {
	/* retention, offset 0 */
	0x00, 0x03, 0x00, 0x0f,
	/* gdhs, offset 4 */
	0x00, 0x20, 0x32, 0x6b, 0xc0, 0xe0, 0xd0, 0x42, 0x03, 0x50, 0x4e,
	0x02, 0x02, 0xd0, 0xe0, 0xc0, 0x22, 0x6b, 0x02, 0x32, 0x50, 0x0f,
	/* power collapse, offset 26 */
	0x00, 0x32, 0xb0, 0x10, 0xe0, 0xd0, 0x6b, 0xc0, 0x42, 0xf0, 0x11, 0x07, 0x01, 0xb0,
	0x50, 0x4e, 0x02, 0x02, 0xc0, 0xd0, 0x12, 0xe0, 0x6b, 0x02, 0x32, 0x50, 0xf0, 0x0f,
};
/* clang-format on */

/* The APQ8009W's also turns the L2 memory off, through PMIC_DATA 4 and 5. */
/* clang-format off */
static const uint8_t l2_seq_8009[] = {
	0x00, 0x03, 0x00, 0x0f,
	0x00, 0x20, 0x32, 0x6b, 0xc0, 0xe0, 0xd0, 0x42, 0x03, 0x50, 0x4e,
	0x02, 0x02, 0xd0, 0xe0, 0xc0, 0x22, 0x6b, 0x02, 0x32, 0x50, 0x0f,
	0x00, 0x32, 0xb0, 0x10, 0xe0, 0xd0, 0x6b, 0xc0, 0x42, 0xf0, 0x51, 0x11, 0x07, 0x01, 0x41,
	0xb0, 0x50, 0x4e, 0x02, 0x02, 0xc0, 0xd0, 0x12, 0xe0, 0x6b, 0x02, 0x32, 0x50, 0xf0, 0x0f,
};
/* clang-format on */

/* With the PM660 the L2 memory stays on through a collapse. */
/* clang-format off */
static const uint8_t l2_seq_660[] = {
	0x00, 0x03, 0x00, 0x0f,
	0x00, 0x20, 0x32, 0x6b, 0xc0, 0xe0, 0xd0, 0x42, 0x03, 0x50, 0x4e,
	0x02, 0x02, 0xd0, 0xe0, 0xc0, 0x22, 0x6b, 0x02, 0x32, 0x50, 0x0f,
	0x00, 0x20, 0x32, 0xb0, 0x6b, 0xc0, 0xe0, 0xd0, 0x42, 0x11, 0x07, 0x01, 0xb0,
	0x50, 0x4e, 0x02, 0x02, 0xd0, 0xe0, 0xc0, 0x22, 0x6b, 0x02, 0x32, 0x52, 0x0f,
};
/* clang-format on */

#define L2_SEQ_GDHS           4
#define L2_SEQ_POWER_COLLAPSE 26

/* What the secure world is told the L2 does in a collapse. */
#define SCM_L2_ON   0
#define SCM_L2_OFF  1
#define SCM_L2_GDHS 3

/* The vendor's SAW settings. The APQ8026's kernel sets only the start
 * of a mode in SPM_CTL. The APQ8009W's writes the whole register, and
 * leaves out the sleep command bit its device tree gives the power
 * collapse modes, as the RPM is told through the MPM instead. */
struct spm_chip {
	uint32_t cpu_cfg;
	uint32_t ctl_wfi, ctl_pc, ctl_l2_pc, ctl_l2_gdhs;
	const uint8_t *l2_seq;
	unsigned l2_len;
	uint32_t l2_pmic_data[6];
	uint32_t scm_l2_pc;
	uint32_t apc_vset, apc_fts426;
};

static const struct spm_chip spm_8026 = {
	.cpu_cfg = 0,
	.ctl_wfi = SPM_CTL_ISAR | SPM_CTL_START(CPU_SEQ_CLOCK_GATING) | SPM_CTL_EN,
	.ctl_pc = SPM_CTL_ISAR | SPM_CTL_START(CPU_SEQ_POWER_COLLAPSE) | SPM_CTL_EN,
	.ctl_l2_pc = SPM_CTL_START(L2_SEQ_POWER_COLLAPSE) | SPM_CTL_EN,
	.l2_seq = l2_seq_8026,
	.l2_len = sizeof l2_seq_8026,
	.l2_pmic_data = { 0x02030080, 0x00030000 },
	.scm_l2_pc = SCM_L2_OFF,
};

static const struct spm_chip spm_8009 = {
	.cpu_cfg = 0x01,
	.ctl_wfi = SPM_CTL_START(CPU_SEQ_CLOCK_GATING) | SPM_CTL_EN,
	.ctl_pc = SPM_CTL_PC_MODE | SPM_CTL_START(CPU_SEQ_POWER_COLLAPSE) | SPM_CTL_EN,
	.ctl_l2_pc = SPM_CTL_PC_MODE | SPM_CTL_START(L2_SEQ_POWER_COLLAPSE) | SPM_CTL_EN,
	.ctl_l2_gdhs = SPM_CTL_PC_MODE | SPM_CTL_START(L2_SEQ_GDHS) | SPM_CTL_EN,
	.l2_seq = l2_seq_8009,
	.l2_len = sizeof l2_seq_8009,
	.l2_pmic_data = { 0x05030080, 0x00030000, 0, 0, 0x00010080, 0x00010000 },
	.scm_l2_pc = SCM_L2_OFF,
	/* PM8916 S2, the APC rail */
	.apc_vset = 0x11741,
};

/* The PM660's APC rail takes its level in mV, in two bytes, the upper
 * one on port 1, so PMIC_DATA 4 and 5 are not the L2 memory's here. */
static const struct spm_chip spm_660 = {
	.cpu_cfg = 0x01,
	.ctl_wfi = SPM_CTL_START(CPU_SEQ_CLOCK_GATING) | SPM_CTL_EN,
	.ctl_pc = SPM_CTL_PC_MODE | SPM_CTL_START(CPU_SEQ_POWER_COLLAPSE) | SPM_CTL_EN,
	.ctl_l2_pc = SPM_CTL_PC_MODE | SPM_CTL_START(L2_SEQ_POWER_COLLAPSE) | SPM_CTL_EN,
	.ctl_l2_gdhs = SPM_CTL_PC_MODE | SPM_CTL_START(L2_SEQ_GDHS) | SPM_CTL_EN,
	.l2_seq = l2_seq_660,
	.l2_len = sizeof l2_seq_660,
	.l2_pmic_data = { 0x05030080, 0x00030000 },
	.scm_l2_pc = SCM_L2_GDHS,
	/* PM660 S1, an FTS426 */
	.apc_fts426 = 0x11400,
};

static const struct spm_chip *spm;
static uint32_t seq_base;

static bool ready, can_collapse, cluster_parked;
static enum idle_level idle_limit = IDLE_CLUSTER;
static uint32_t collapses, cluster_collapses, bailouts;

#define ACC_PWR_STATUS 0x08
#define ACC_COLLAPSED  BIT(19)
#define CPUS_123       (BIT(1) | BIT(2) | BIT(3))

int cpu_suspend(uint32_t flag);
void secondary_park(void);
void cpu_entry(void);
extern volatile uint32_t park_count[16];
extern uint32_t park_info[16];

static uint32_t entry_pa(void (*fn)(void))
{
	return (uint32_t)(uintptr_t)(chip == &chip_8009 ? cpu_entry : fn) + phys_offset;
}

/* The newer SAWs give their sequence memory's size in words. */
static void load_seq(uint32_t saw, const uint8_t *seq, unsigned len)
{
	unsigned words = seq_base == 0x400 ? readl(saw + SAW_ID) >> 24 : 32;
	if (words > 32)
		words = 32;
	for (unsigned w = 0; w < words; w++) {
		uint32_t v = 0;
		for (unsigned b = 0; b < 4; b++)
			if (w * 4 + b < len)
				v |= (uint32_t)seq[w * 4 + b] << (b * 8);
		writel(v, saw + seq_base + w * 4);
	}
}

enum spm_mode {
	SPM_CLOCK_GATING,
	SPM_POWER_COLLAPSE
};

static void spm_cpu_mode(enum spm_mode mode)
{
	if (!ready)
		return;
	writel(mode == SPM_POWER_COLLAPSE ? spm->ctl_pc : spm->ctl_wfi, SAW_CPU0 + SAW_SPM_CTL);
	dsb();
}

static void qtmr_irq(void)
{
	writel(0, QTMR_CNTP_CTL);
}

/* The MPM watches the wake-up sources while the cluster is off. Its
 * register image in RPM memory is copied into the hardware when the RPM
 * is interrupted, and the pins that woke it come back in its status
 * words, as the vendor kernel reads them; the wake-up time is in system
 * counter ticks. */
static uint32_t extra_pins[2], extra_high[2], extra_falling[2], armed[2];

static void mpm_wake_irq(void)
{
	for (unsigned i = 0; i < 2; i++) {
		uint32_t pending = readl(VMPM + 4 * (10 + i)) & armed[i];
		if (pending) {
			irq_last = IRQ_LAST_MPM + 32 * i + (unsigned)__builtin_ctz(pending);
			return;
		}
	}
}

static bool touch_wakes = true;

void wake_pin_touch(bool on)
{
	touch_wakes = on;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	if (level == WAKE_PIN_OFF) {
		extra_pins[pin / 32] &= ~BIT(pin % 32);
		return;
	}
	extra_pins[pin / 32] |= BIT(pin % 32);
	if (level == WAKE_PIN_HIGH)
		extra_high[pin / 32] |= BIT(pin % 32);
	else
		extra_high[pin / 32] &= ~BIT(pin % 32);
}

/* A pin whose pulse may be too short for the MPM to see as a level. */
void wake_pin_falling(unsigned pin, bool on)
{
	wake_pin_set(pin, on ? WAKE_PIN_LOW : WAKE_PIN_OFF);
	if (on)
		extra_falling[pin / 32] |= BIT(pin % 32);
	else
		extra_falling[pin / 32] &= ~BIT(pin % 32);
}

/* The SDA429W's vendor kernel waits for each write to read back. */
static bool mpm_write(unsigned word, uint32_t value)
{
	uint32_t reg = VMPM + 4 * word;
	writel(value, reg);
	return !chip_is_429() || reg_wait(reg, ~0u, value, MPM_WRITE_US);
}

bool mpm_arm(uint64_t wake_t)
{
	static bool logged_failure;
	bool taken = true;
	uint32_t enable[2] = { extra_pins[0], BIT(MPM_PIN_PMIC - 32) | extra_pins[1] };
	if (touch_wakes)
		enable[MPM_PIN_TOUCH / 32] |= BIT(MPM_PIN_TOUCH % 32);
	uint32_t polarity[2] = { extra_high[0], BIT(MPM_PIN_PMIC - 32) | extra_high[1] };
	for (unsigned i = 0; i < 2; i++) {
		armed[i] = enable[i];
		writel((uint32_t)(wake_t >> (32 * i)), VMPM + 4 * i);
		taken &= mpm_write(2 + i, enable[i]);
		taken &= mpm_write(4 + i, extra_falling[i]);
		taken &= mpm_write(6 + i, 0);
		taken &= mpm_write(8 + i, polarity[i]);
		taken &= mpm_write(10 + i, 0);
	}
	dsb();
	if (!taken) {
		if (!logged_failure)
			log_printf("spm: the MPM does not take the wake-up sources\n");
		logged_failure = true;
		return false;
	}
	writel(APCS_IPC_MPM, APCS_IPC);
	dsb();
	return true;
}

/* Idle with the core, or the whole cluster, powered down until the next
 * tick or interrupt. The core's own timer goes down with it, so the
 * wake-up comes from the memory-mapped timer, or from the MPM when the
 * cluster is off. Turning the cluster off and on takes several ms, so
 * it is only done for longer sleeps. */
void cpu_idle(bool cluster)
{
	/* With interrupts masked, an event posted before this point is seen
	 * here and one posted after it ends the wait: wfi returns for a
	 * masked interrupt, and it is taken on unmasking. */
	uint32_t ppis;
	__asm__ volatile("cpsid i" ::: "memory");
	if (!can_collapse || idle_limit == IDLE_WFI) {
		if (!sched_has_pending())
			wfi();
		__asm__ volatile("cpsie i" ::: "memory");
		return;
	}
	uint64_t deadline = timer_read_deadline();
	int64_t left = (int64_t)(deadline - timer_count());
	if (left <= 0 || sched_has_pending()) {
		__asm__ volatile("cpsie i" ::: "memory");
		return;
	}
	if (chip_is_429()) {
		int slept = psci_idle(deadline, cluster, &idle_limit);
		if (slept < 0)
			bailouts++;
		else if (slept >= IDLE_GDHS)
			cluster_collapses++;
		else if (slept == IDLE_CORE)
			collapses++;
		__asm__ volatile("cpsie i" ::: "memory");
		return;
	}
	cluster = cluster && cluster_parked && idle_limit >= IDLE_GDHS && left >= timer_hz() / 50;
	bool gdhs = cluster && idle_limit == IDLE_GDHS;
	if (gdhs && !spm->ctl_l2_gdhs)
		cluster = gdhs = false;
	/* Only a full collapse goes through the RPM, as the vendor's does. */
	if (cluster && !gdhs && !mpm_arm(deadline))
		cluster = false;
	if (cluster)
		writel(gdhs ? spm->ctl_l2_gdhs : spm->ctl_l2_pc, SAW_L2 + SAW_SPM_CTL);
	/* Off while the halves change, or one half-written may be past. */
	writel(0, QTMR_CNTP_CTL);
	writel((uint32_t)deadline, QTMR_CNTP_CVAL_LO);
	writel((uint32_t)(deadline >> 32), QTMR_CNTP_CVAL_HI);
	writel(1, QTMR_CNTP_CTL);
	ppis = gic_cpu_save();
	spm_cpu_mode(SPM_POWER_COLLAPSE);
	if (cpu_suspend(gdhs ? SCM_L2_GDHS : cluster ? spm->scm_l2_pc : SCM_L2_ON) == 0) {
		if (cluster)
			cluster_collapses++;
		else
			collapses++;
		gic_cpu_restore(ppis);
		timer_resume();
	} else {
		bailouts++;
	}
	spm_cpu_mode(SPM_CLOCK_GATING);
	if (cluster)
		writel(0, SAW_L2 + SAW_SPM_CTL);
	__asm__ volatile("cpsie i" ::: "memory");
}

void cpu_idle_limit(enum idle_level level)
{
	if (level == IDLE_SYSTEM && chip_is_429() && can_collapse)
		rpm_system_sleep_votes();
	idle_limit = level;
}

void cpu_idle_stats(uint32_t *c, uint32_t *cc, uint32_t *b)
{
	*c = collapses;
	*cc = cluster_collapses;
	*b = bailouts;
}

/* Power-up sequence of a secondary core's ACC, from reset into the
 * secure world's cold boot path. */
static void release_secondary(unsigned cpu)
{
	uint32_t acc = APCS_ACC(cpu);
	writel(0x00000033, acc + 0x04);
	writel(0x10000001, acc + 0x14);
	dsb();
	delay_us(2);
	writel(0x00000031, acc + 0x04);
	writel(0x00000039, acc + 0x04);
	dsb();
	delay_us(2);
	writel(0x00020038, acc + 0x04);
	dsb();
	delay_us(2);
	writel(0x00020008, acc + 0x04);
	writel(0x00020088, acc + 0x04);
	dsb();
}

/* Parked by the image that started this one from RAM. Writing the sequence
 * memory of a collapsed core aborts. */
static bool is_parked(unsigned cpu)
{
	return readl(SAW_CPU0 + cpu * 0x10000 + SAW_SPM_CTL) == spm->ctl_pc &&
	       (readl(APCS_ACC(cpu) + ACC_PWR_STATUS) & ACC_COLLAPSED);
}

static bool park_secondaries(void)
{
	uint32_t park = entry_pa(secondary_park);
	int c = scm_set_boot_addr(park, CPUS_123, false);
	int w = scm_set_boot_addr(park, CPUS_123, true);
	if (c || w) {
		log_printf("spm: secondary boot address not accepted (%d %d)\n", c, w);
		return false;
	}
	bool parked[4] = { false };
	for (unsigned cpu = 1; cpu < 4; cpu++) {
		parked[cpu] = is_parked(cpu);
		if (parked[cpu])
			continue;
		uint32_t saw = SAW_CPU0 + cpu * 0x10000;
		load_seq(saw, cpu_seq, sizeof cpu_seq);
		writel(spm->cpu_cfg, saw + SAW_CFG);
		writel(0x3c102800, saw + SAW_SPM_DLY);
		writel(spm->ctl_wfi & ~SPM_CTL_EN, saw + SAW_SPM_CTL);
	}
	park_info[0] = SAW_CPU0 - chip->io_offset;
	park_info[1] = chip->handoff_lock - chip->io_offset;
	park_info[2] = spm->ctl_pc;
	dcache_clean_invalidate_range(park_info, sizeof park_info);
	dcache_clean_invalidate_range((const void *)park_count, sizeof park_count);
	bool ok = true;
	for (unsigned cpu = 1; cpu < 4; cpu++) {
		if (parked[cpu]) {
			log_printf("spm: cpu%u parked already\n", cpu);
			continue;
		}
		release_secondary(cpu);
		uint32_t t0 = time_us(), st;
		do {
			dcache_invalidate_range((const void *)park_count, sizeof park_count);
			st = readl(APCS_ACC(cpu) + ACC_PWR_STATUS);
		} while ((!park_count[cpu] || !(st & ACC_COLLAPSED)) && time_us() - t0 < 100000);
		if (!park_count[cpu] || !(st & ACC_COLLAPSED)) {
			log_printf("spm: cpu%u did not park, status %08lx\n", cpu, st);
			ok = false;
		}
	}
	return ok;
}

/* The L2 SAW controls the APC rail once the cluster collapses. The
 * vendor's regulator driver gives it the rail's level first. Only port
 * 0's data comes back in the status. */
static bool vctl_send(uint8_t level, unsigned port, uint32_t *sts)
{
	uint32_t data = level | port << 16;
	writel(1, SAW_L2 + SAW_RST);
	writel(data, SAW_L2 + SAW_VCTL);
	writel(data, SAW_L2 + SAW_PMIC_DATA(3));
	dsb();
	for (unsigned us = 0; us < 500; us++) {
		delay_us(1);
		*sts = readl(SAW_L2 + SAW_PMIC_STS);
		if (!(*sts & 0x30000) && (port || (*sts & 0xff) == level))
			return true;
	}
	return false;
}

#define FTS426_TYPE     0x1c
#define FTS426_SUBTYPE  0x0a
#define FTS426_VALID_LB 0x42

static bool apc_fts426_init(uint32_t base)
{
	uint8_t id[2] = { 0 }, mv[2] = { 0 };
	uint32_t sts = 0;
	if (spmi_read(base + 0x04, id, 2) || id[0] != FTS426_TYPE || id[1] != FTS426_SUBTYPE) {
		log_printf("spm: APC rail type %02x %02x, not an FTS426\n", id[0], id[1]);
		return false;
	}
	if (spmi_read(base + FTS426_VALID_LB, mv, 2)) {
		log_printf("spm: APC rail level not read\n");
		return false;
	}
	unsigned level = (unsigned)mv[1] << 8 | mv[0];
	if (level < 500 || level > 1352) {
		log_printf("spm: APC rail at %u mV, not believed\n", level);
		return false;
	}
	if (!vctl_send(mv[0], 0, &sts) || !vctl_send(mv[1], 1, &sts)) {
		log_printf("spm: APC rail %u mV not taken, status %08lx\n", level, sts);
		return false;
	}
	log_printf("spm: APC rail %u mV\n", level);
	return true;
}

static bool apc_level_init(void)
{
	if (spm->apc_fts426)
		return apc_fts426_init(spm->apc_fts426);
	if (!spm->apc_vset)
		return true;
	uint8_t level = pmic_read(spm->apc_vset);
	uint32_t sts = 0;
	if (!vctl_send(level, 0, &sts)) {
		log_printf("spm: APC rail level %02x not taken, status %08lx\n", level, sts);
		return false;
	}
	log_printf("spm: APC rail level %02x\n", level);
	return true;
}

static void attach_wake_irqs(void)
{
	writel(0, QTMR_CNTP_CTL);
	irq_attach(IRQ_QTMR_FRAME0, qtmr_irq);
	irq_set_edge(IRQ_MPM_WAKE);
	irq_attach(IRQ_MPM_WAKE, mpm_wake_irq);
}

bool cpu_idle_init(void)
{
	/* Its SAWs are elsewhere, its PM660 feeds the cores from another rail
	 * and its secure world only takes PSCI. */
	if (chip_is_429()) {
		can_collapse = psci_idle_init();
		idle_limit = can_collapse ? IDLE_GDHS : IDLE_WFI;
		if (can_collapse)
			attach_wake_irqs();
		return can_collapse;
	}
	spm = chip != &chip_8009 ? &spm_8026 : pmic_is_pm660() ? &spm_660 : &spm_8009;
	/* The sequence memory moved in versions 2.3 and 3.0, which read
	 * as 3.0 and 1.0. */
	uint32_t ver = readl(SAW_CPU0 + SAW_VERSION), major = ver >> 28,
		 minor = (ver >> 16) & 0xfff;
	if (major == 2 && minor == 1) {
		seq_base = 0x80;
	} else if ((major == 3 || major == 1) && minor == 0) {
		seq_base = 0x400;
	} else {
		log_printf("spm: unexpected SAW version %08lx\n", ver);
		return false;
	}
	log_printf("spm: SAW version %lu.%lu\n", major, minor);
	load_seq(SAW_CPU0, cpu_seq, sizeof cpu_seq);
	writel(spm->cpu_cfg, SAW_CPU0 + SAW_CFG);
	writel(0x3c102800, SAW_CPU0 + SAW_SPM_DLY);
	writel(0, SAW_L2 + SAW_SPM_CTL);
	load_seq(SAW_L2, spm->l2_seq, spm->l2_len);
	writel(0x14, SAW_L2 + SAW_CFG);
	writel(0x3c102800, SAW_L2 + SAW_SPM_DLY);
	for (unsigned i = 0; i < ARRAY_SIZE(spm->l2_pmic_data); i++)
		if (spm->l2_pmic_data[i])
			writel(spm->l2_pmic_data[i], SAW_L2 + SAW_PMIC_DATA(i));
	/* An unknown PMIC's APC rail is not known at all: the L2 SAW is not
	 * given it, and the cluster does not collapse. */
	bool apc = pmic_is_known() && apc_level_init();
	if (!pmic_is_known())
		log_printf("spm: no APC rail level for this PMIC, no cluster collapse\n");
	ready = true;
	spm_cpu_mode(SPM_CLOCK_GATING);
	int ret = scm_set_boot_addr(entry_pa(cpu_resume), BIT(0), true);
	if (ret)
		log_printf("spm: warm boot address not accepted (%d)\n", ret);
	can_collapse = !ret;
	cluster_parked = can_collapse && park_secondaries() && apc;
	attach_wake_irqs();
	return true;
}
