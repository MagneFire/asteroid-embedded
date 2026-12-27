/* Broadcom VideoCore IV 3D: its clock and reset, lists submitted by physical address, and a clear
 * to check them. The V3D reads its lists and writes its targets in DRAM without the cache (the
 * M4U is off), so all of it is in GPU_BASE, mapped uncached. */
#include "asteroid.h"
#include "vc4.h"

/* The clock gates take SW gating in bit 1 and enable in bit 0, and report running in bit 16. */
#define GATE_EN      BIT(0)
#define GATE_SW      BIT(1)
#define GATE_RUNNING BIT(16)

#define KPROC_ARM_SWITCH_GATE 0x210
#define MM_POLICY_MASK0       0x010
#define MM_SWITCH_POLICY      BIT(0)
#define V3D_POLICY            BIT(7)
#define MM_SWITCH_AXI_GATE    (MM_CCU_BASE + 0x200)
#define MM_V3D_GATE           0x270
#define MM_SOFT_RSTN0         0x04
#define V3D_SOFT_RSTN         BIT(5)

#define RESET_HOLD_US   10
#define CLOCK_WAIT_US   1000
#define IDLE_WAIT_US    10000
#define SELFTEST_MS     100
#define SELFTEST_SIZE   128
#define SELFTEST_COLOR  0xff123456u
#define SELFTEST_POISON 0xdeadbeefu

static bool ready, arm_switch_saved;
static uint32_t arm_switch_before;
static volatile uint32_t irq_status;

static void vc4_irq(void)
{
	uint32_t status = readl(V3D_INTCTL);
	writel(status & V3D_INT_ALL, V3D_INTCTL);
	irq_status |= status;
}

static void restore_arm_switch(void)
{
	if (!arm_switch_saved)
		return;
	ccu_unlock(KPROC_CCU_BASE);
	writel(arm_switch_before, KPROC_CCU_BASE + KPROC_ARM_SWITCH_GATE);
	ccu_lock(KPROC_CCU_BASE);
	arm_switch_saved = false;
}

static void power_off(void)
{
	if (!ccu_gate(MM_CCU_BASE, MM_V3D_GATE, GATE_EN, GATE_RUNNING, false))
		log_printf("v3d: clock still runs, gate %08lx\n", readl(MM_CCU_BASE + MM_V3D_GATE));
	ccu_policy_mask(MM_CCU_BASE, MM_POLICY_MASK0, V3D_POLICY, false);
	restore_arm_switch();
	pwrmgr_set_mm_v3d(false);
}

static bool wait_running(uint32_t reg)
{
	uint32_t t0 = time_us();
	while (!(readl(reg) & GATE_RUNNING)) {
		if (time_us() - t0 > CLOCK_WAIT_US)
			return false;
		wdt_feed();
	}
	return true;
}

/* Powers the V3D up as the vendor's clock code does. The processor's AXI switch is kept from
 * gating by itself on A1, or a V3D access can time out on it. The V3D's own AXI clock comes from
 * the multimedia switch the display already runs; the policy engine has to be told to let the
 * V3D's clock through. */
static bool power_on(void)
{
	if (!pwrmgr_set_mm_v3d(true)) {
		log_printf("v3d: multimedia island not available\n");
		return false;
	}
	ccu_unlock(KPROC_CCU_BASE);
	arm_switch_before = readl(KPROC_CCU_BASE + KPROC_ARM_SWITCH_GATE);
	arm_switch_saved = true;
	writel(arm_switch_before | GATE_SW | GATE_EN, KPROC_CCU_BASE + KPROC_ARM_SWITCH_GATE);
	ccu_lock(KPROC_CCU_BASE);

	if (!(readl(MM_SWITCH_AXI_GATE) & GATE_RUNNING)) {
		bool ok = ccu_policy_mask(MM_CCU_BASE, MM_POLICY_MASK0, MM_SWITCH_POLICY, true);
		if (!ok || !wait_running(MM_SWITCH_AXI_GATE)) {
			log_printf("v3d: multimedia switch not running, gate %08lx\n",
				   readl(MM_SWITCH_AXI_GATE));
			restore_arm_switch();
			pwrmgr_set_mm_v3d(false);
			return false;
		}
	}
	if (!ccu_policy_mask(MM_CCU_BASE, MM_POLICY_MASK0, V3D_POLICY, true)) {
		log_printf("v3d: policy change did not finish\n");
		restore_arm_switch();
		pwrmgr_set_mm_v3d(false);
		return false;
	}
	ccu_unlock(MM_CCU_BASE);
	writel(readl(MM_CCU_BASE + MM_V3D_GATE) | GATE_SW, MM_CCU_BASE + MM_V3D_GATE);
	ccu_lock(MM_CCU_BASE);
	if (!ccu_gate(MM_CCU_BASE, MM_V3D_GATE, GATE_EN, GATE_RUNNING, true)) {
		log_printf("v3d: clock not running, gate %08lx\n",
			   readl(MM_CCU_BASE + MM_V3D_GATE));
		power_off();
		return false;
	}
	rst_pulse(MM_RST_BASE, MM_SOFT_RSTN0, V3D_SOFT_RSTN, RESET_HOLD_US);
	return true;
}

/* The vendor's reset: both threads, the caches and counters, and the binning overflow pool. */
static void reset(void)
{
	writel(V3D_CTCS_RESET, V3D_CT0CS);
	writel(V3D_CTCS_RESET, V3D_CT1CS);
	writel(V3D_L2CACTL_CLR, V3D_L2CACTL);
	writel(V3D_L2CACTL_ENA, V3D_L2CACTL);
	writel(V3D_L2CACTL_CLR, V3D_L2CACTL);
	writel(V3D_CTCS_RESET, V3D_CT0CS);
	writel(V3D_CTCS_RESET, V3D_CT1CS);
	writel(1, V3D_RFC);
	writel(1, V3D_BFC);
	writel(V3D_SLCACTL_ALL, V3D_SLCACTL);
	writel(0, V3D_VPACNTL);
	writel(0, V3D_VPMBASE);
	writel(vc4_pa(VC4_OVERFLOW_OFF), V3D_BPOA);
	writel(VC4_OVERFLOW_SIZE, V3D_BPOS);
	writel(V3D_INT_ALL, V3D_INTCTL);
	writel(V3D_INT_ENABLED, V3D_INTENA);
}

static bool is_idle(void)
{
	return !((readl(V3D_CT0CS) | readl(V3D_CT1CS)) & V3D_CTCS_RUN) &&
	       !(readl(V3D_PCS) & V3D_PCS_BUSY);
}

static bool wait_idle(uint32_t limit_us)
{
	uint32_t t0 = time_us();
	while (!is_idle()) {
		if (time_us() - t0 > limit_us)
			return false;
		wdt_feed();
	}
	return true;
}

static void dump(const char *why)
{
	log_printf("v3d: %s: cs %08lx %08lx ca %08lx %08lx ea %08lx %08lx pcs %08lx err %08lx "
		   "int %08lx\n",
		   why, readl(V3D_CT0CS), readl(V3D_CT1CS), readl(V3D_CT0CA), readl(V3D_CT1CA),
		   readl(V3D_CT0EA), readl(V3D_CT1EA), readl(V3D_PCS), readl(V3D_ERRSTAT),
		   readl(V3D_INTCTL));
}

static void halt_threads(void)
{
	writel(V3D_CTCS_RUN, V3D_CT0CS);
	writel(V3D_CTCS_RUN, V3D_CT1CS);
	writel(0, V3D_CT0CA);
	writel(0, V3D_CT0EA);
	writel(0, V3D_CT1CA);
	writel(0, V3D_CT1EA);
	writel(V3D_CTCS_RESET, V3D_CT0CS);
	writel(V3D_CTCS_RESET, V3D_CT1CS);
	if (!wait_idle(IDLE_WAIT_US)) {
		dump("hard reset after busy halt");
		rst_pulse(MM_RST_BASE, MM_SOFT_RSTN0, V3D_SOFT_RSTN, RESET_HOLD_US);
	}
}

bool vc4_init(void)
{
	if (ready)
		return true;
	if (!power_on())
		return false;
	uint32_t id0 = readl(V3D_IDENT0);
	log_printf("v3d: ident %08lx %08lx %08lx %08lx, mm switch gate %08lx, v3d gate %08lx\n",
		   id0, readl(V3D_IDENT1), readl(V3D_IDENT2), readl(V3D_IDENT3),
		   readl(MM_SWITCH_AXI_GATE), readl(MM_CCU_BASE + MM_V3D_GATE));
	if ((id0 & V3D_IDENT0_MASK) != V3D_IDENT0_MAGIC) {
		log_printf("v3d: not a V3D\n");
		power_off();
		return false;
	}
	reset();
	irq_status = 0;
	irq_attach(IRQ_V3D, vc4_irq);
	irq_unmask(IRQ_V3D);
	ready = true;
	return true;
}

void vc4_suspend(void)
{
	if (!ready)
		return;
	if (!wait_idle(IDLE_WAIT_US))
		dump("busy at suspend");
	irq_mask(IRQ_V3D);
	halt_threads();
	writel(V3D_INT_ALL, V3D_INTDIS);
	writel(V3D_INT_ALL, V3D_INTCTL);
	irq_status = 0;
	power_off();
	ready = false;
}

bool vc4_ready(void)
{
	return ready;
}

/* Cleans the V3D's L2 and slice caches, which the lists and textures are read through. */
static void vc4_flush_caches(void)
{
	writel(V3D_L2CACTL_CLR, V3D_L2CACTL);
	writel(V3D_SLCACTL_ALL, V3D_SLCACTL);
}

static bool fail(const char *why)
{
	dump(why);
	halt_threads();
	reset();
	return false;
}

bool vc4_submit_cl(uint32_t ct0ca, uint32_t ct0ea, uint32_t ct1ca, uint32_t ct1ea,
		   uint32_t timeout_ms)
{
	bool bin = ct0ca != ct0ea, render = ct1ca != ct1ea;
	if (!ready)
		return false;
	if (!bin && !render)
		return true;
	if (bin) {
		writel(vc4_pa(VC4_OVERFLOW_OFF), V3D_BPOA);
		writel(VC4_OVERFLOW_SIZE, V3D_BPOS);
	}
	irq_status = 0;
	writel(V3D_INT_ALL, V3D_INTCTL);
	writel(V3D_INT_ENABLED, V3D_INTENA);
	writel(1, V3D_BFC);
	writel(1, V3D_RFC);
	vc4_flush_caches();
	dsb();
	/* Writing a thread's end address starts it. */
	if (bin) {
		writel(ct0ca, V3D_CT0CA);
		writel(ct0ea, V3D_CT0EA);
	}
	if (render) {
		writel(ct1ca, V3D_CT1CA);
		writel(ct1ea, V3D_CT1EA);
	}

	uint32_t done = render ? V3D_INT_FRDONE : V3D_INT_FLDONE;
	uint32_t t0 = time_us();
	while (1) {
		uint32_t flags = irq_save();
		uint32_t status = irq_status | readl(V3D_INTCTL);
		if (status & done) {
			irq_restore(flags);
			break;
		}
		if (time_us() - t0 > timeout_ms * 1000) {
			irq_restore(flags);
			return fail("timeout");
		}
		wfi();
		irq_restore(flags);
		wdt_feed();
	}
	if (!wait_idle(IDLE_WAIT_US))
		return fail("not idle after done");
	writel(V3D_INT_ALL, V3D_INTCTL);
	dsb();
	if ((readl(V3D_CT0CS) | readl(V3D_CT1CS)) & V3D_CTCS_ERR)
		return fail("error");
	return true;
}

static void tile_coordinates(uint8_t **p, uint32_t x, uint32_t y)
{
	vc4_put8(p, VC4_PACKET_TILE_COORDINATES);
	vc4_put8(p, x);
	vc4_put8(p, y);
}

uint32_t vc4_build_clear_rcl(uint8_t *out, uint32_t target, uint32_t width, uint32_t height,
			     uint32_t color)
{
	return vc4_build_rcl(out, target, width, height, color, 0);
}

uint32_t vc4_build_rcl(uint8_t *out, uint32_t target, uint32_t width, uint32_t height,
		       uint32_t color, uint32_t tile_lists)
{
	uint8_t *p = out;
	uint32_t tiles_x = (width + VC4_TILE_PIXELS - 1) / VC4_TILE_PIXELS;
	uint32_t tiles_y = (height + VC4_TILE_PIXELS - 1) / VC4_TILE_PIXELS;

	vc4_put8(&p, VC4_PACKET_CLEAR_COLORS);
	vc4_put32(&p, color);
	vc4_put32(&p, color);
	vc4_put32(&p, 0);
	vc4_put8(&p, 0);
	/* A store of nothing is what loads the clear colour into the tile buffer. */
	tile_coordinates(&p, 0, 0);
	vc4_put8(&p, VC4_PACKET_STORE_TILE_BUFFER_GENERAL);
	vc4_put16(&p, VC4_STORE_NONE);
	vc4_put32(&p, 0);
	vc4_put8(&p, VC4_PACKET_TILE_RENDERING_MODE_CONFIG);
	vc4_put32(&p, target);
	vc4_put16(&p, width);
	vc4_put16(&p, height);
	vc4_put16(&p, VC4_CONFIG_LINEAR_RGBA8888);
	for (uint32_t y = 0; y < tiles_y; y++) {
		for (uint32_t x = 0; x < tiles_x; x++) {
			bool last = x == tiles_x - 1 && y == tiles_y - 1;
			tile_coordinates(&p, x, y);
			if (tile_lists) {
				if (!x && !y)
					vc4_put8(&p, VC4_PACKET_WAIT_ON_SEMAPHORE);
				vc4_put8(&p, VC4_PACKET_BRANCH_TO_SUB_LIST);
				vc4_put32(&p,
					  tile_lists + (y * tiles_x + x) * VC4_TILE_BLOCK_BYTES);
			}
			vc4_put8(&p, last ? VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF :
					    VC4_PACKET_STORE_MS_TILE_BUFFER);
		}
	}
	return (uint32_t)(p - out);
}

bool vc4_clear_selftest(void)
{
	volatile uint32_t *px = vc4_ptr(VC4_SCRATCH_OFF);
	uint32_t size = SELFTEST_SIZE, want = SELFTEST_COLOR;
	uint32_t pixels = size * size, bad = 0, first = 0;
	uint32_t rcl = vc4_pa(VC4_RCL_OFF);

	if (!ready)
		return false;
	for (uint32_t i = 0; i < pixels; i++)
		px[i] = SELFTEST_POISON;
	uint32_t len = vc4_build_clear_rcl(vc4_ptr(VC4_RCL_OFF), vc4_pa(VC4_SCRATCH_OFF), size,
					   size, want);
	if (!vc4_submit_cl(0, 0, rcl, rcl + len, SELFTEST_MS)) {
		log_printf("v3d: clear self-test did not finish\n");
		return false;
	}
	for (uint32_t i = 0; i < pixels; i++) {
		if (px[i] != want && !bad++)
			first = i;
	}
	if (bad)
		log_printf("v3d: clear self-test: %lu of %lu pixels wrong, pixel %lu is %08lx, "
			   "wanted %08lx\n",
			   bad, pixels, first, px[first], want);
	else
		log_printf("v3d: clear self-test ok, %lux%lu\n", size, size);
	return !bad;
}
