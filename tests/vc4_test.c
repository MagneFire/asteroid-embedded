/* The V3D driver against a fake: its clock and reset sequence, and the render list of the clear
 * self-test, which the fake walks as the hardware would and draws. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu/vc4.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

uint8_t *vc4_host_pool;

#define KPROC_GATE (KPROC_CCU_BASE + KPROC_ARM_SWITCH_GATE)
#define V3D_GATE   (MM_CCU_BASE + MM_V3D_GATE)

/* What the fake V3D and clock managers do. */
static uint32_t regs[0x1000 / 4], now, ident0, kproc_gate, v3d_gate, mm_mask, log_n;
static bool mm_switch_running, mm_switch_obeys, v3d_clock, v3d_policy, hang, wrong_colour;
static unsigned resets_pulsed, unlocks;

static struct {
	uint32_t reg, val;
} wlog[256];

static void fake_reset(void)
{
	hang = wrong_colour = false;
	ident0 = 0x02443356u;
	kproc_gate = v3d_gate = mm_mask = 0;
	mm_switch_running = true;
	mm_switch_obeys = true;
	v3d_clock = v3d_policy = false;
	resets_pulsed = unlocks = log_n = 0;
	memset(regs, 0, sizeof regs);
}

uint32_t time_us(void)
{
	return now += 10;
}

void delay_us(uint32_t us)
{
	now += us;
}

void wdt_feed(void)
{
}

void log_printf(const char *fmt, ...)
{
}

void dsb(void)
{
}

void dmb(void)
{
}

void ccu_unlock(uint32_t ccu)
{
	unlocks++;
}

void ccu_lock(uint32_t ccu)
{
	CHECK(unlocks);
	unlocks--;
}

bool ccu_gate(uint32_t ccu, uint32_t reg_off, uint32_t en_bit, uint32_t stpr_bit, bool on)
{
	CHECK(ccu == MM_CCU_BASE && reg_off == MM_V3D_GATE && en_bit == BIT(0) &&
	      stpr_bit == BIT(16));
	v3d_clock = on;
	v3d_gate = on ? v3d_gate | GATE_EN : v3d_gate & ~GATE_EN;
	return true;
}

bool ccu_policy_mask(uint32_t ccu, uint32_t mask_off, uint32_t bit, bool on)
{
	CHECK(ccu == MM_CCU_BASE && mask_off == 0x10);
	mm_mask = on ? mm_mask | bit : mm_mask & ~bit;
	if (bit == MM_SWITCH_POLICY && on && mm_switch_obeys)
		mm_switch_running = true;
	if (bit == V3D_POLICY)
		v3d_policy = on;
	return true;
}

static void (*irq_fn)(void);
static bool irq_enabled;

void irq_attach(unsigned id, void (*fn)(void))
{
	CHECK(id == IRQ_V3D);
	irq_fn = fn;
}

void irq_unmask(unsigned id)
{
	CHECK(id == IRQ_V3D);
	irq_enabled = true;
}

void irq_mask(unsigned id)
{
	CHECK(id == IRQ_V3D);
	irq_enabled = false;
}

uint32_t irq_save(void)
{
	return 0;
}

void irq_restore(uint32_t flags)
{
	(void)flags;
}

static bool mm_v3d_held;

bool pwrmgr_mm_v3d(bool on)
{
	mm_v3d_held = on;
	return true;
}

void rst_pulse(uint32_t rst_base, uint32_t reg_off, uint32_t bit, uint32_t hold_us)
{
	CHECK(rst_base == MM_RST_BASE && reg_off == 0x04 && bit == BIT(5) && hold_us > 0);
	CHECK(v3d_clock && v3d_policy);
	resets_pulsed++;
}

/* The render list as the V3D reads it: every packet whole, the last the end of the frame. A
 * store writes the tile buffer, which holds what the last clear colours said. */
static bool render(uint32_t ca, uint32_t ea)
{
	const uint8_t *p = vc4_host_pool + (ca - GPU_BASE), *end = vc4_host_pool + (ea - GPU_BASE);
	uint32_t clear = 0, target = 0, w = 0, h = 0, tx = 0, ty = 0;
	bool configured = false, eof = false;

	while (p < end && !eof) {
		switch (*p) {
		case VC4_PACKET_CLEAR_COLORS:
			memcpy(&clear, p + 1, 4);
			p += 14;
			break;
		case VC4_PACKET_STORE_TILE_BUFFER_GENERAL: {
			uint16_t bits;
			memcpy(&bits, p + 1, 2);
			if (bits != VC4_STORE_NONE)
				return false;
			p += 7;
			break;
		}
		case VC4_PACKET_TILE_RENDERING_MODE_CONFIG: {
			uint16_t w16, h16, bits;
			memcpy(&target, p + 1, 4);
			memcpy(&w16, p + 5, 2);
			memcpy(&h16, p + 7, 2);
			memcpy(&bits, p + 9, 2);
			if (bits != VC4_CONFIG_LINEAR_RGBA8888)
				return false;
			w = w16;
			h = h16;
			configured = true;
			p += 11;
			break;
		}
		case VC4_PACKET_TILE_COORDINATES:
			tx = p[1];
			ty = p[2];
			p += 3;
			break;
		case VC4_PACKET_STORE_MS_TILE_BUFFER:
		case VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF: {
			uint32_t *px = (uint32_t *)(vc4_host_pool + (target - GPU_BASE));
			if (!configured)
				return false;
			for (uint32_t y = ty * 64; y < (ty + 1) * 64 && y < h; y++)
				for (uint32_t x = tx * 64; x < (tx + 1) * 64 && x < w; x++)
					px[y * w + x] = wrong_colour ? clear ^ 1 : clear;
			eof = *p == VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF;
			p++;
			break;
		}
		default:
			return false;
		}
	}
	return eof && p == end;
}

uint32_t readl(uint32_t a)
{
	if (a >= V3D_BASE && a < V3D_BASE + 0x1000) {
		if (a == V3D_IDENT0)
			return ident0;
		return regs[(a - V3D_BASE) / 4];
	}
	if (a == KPROC_GATE)
		return kproc_gate;
	if (a == MM_SWITCH_AXI_GATE)
		return mm_switch_running ? GATE_RUNNING : 0;
	if (a == V3D_GATE)
		return v3d_gate | (v3d_clock ? GATE_RUNNING : 0);
	printf("FAIL read %08x\n", a);
	failures++;
	return 0;
}

void writel(uint32_t v, uint32_t a)
{
	if (a >= V3D_BASE && a < V3D_BASE + 0x1000) {
		CHECK(v3d_clock);
		if (log_n < ARRAY_SIZE(wlog)) {
			wlog[log_n].reg = a;
			wlog[log_n++].val = v;
		}
		if (a == V3D_INTCTL) {
			regs[(a - V3D_BASE) / 4] &= ~v;
			return;
		}
		regs[(a - V3D_BASE) / 4] = v;
		if (a == V3D_CT1EA && v != regs[(V3D_CT1CA - V3D_BASE) / 4] && !hang) {
			if (render(regs[(V3D_CT1CA - V3D_BASE) / 4], v))
				regs[(V3D_INTCTL - V3D_BASE) / 4] |= V3D_INT_FRDONE;
			else {
				regs[(V3D_CT1CS - V3D_BASE) / 4] |= V3D_CTCS_ERR;
				regs[(V3D_INTCTL - V3D_BASE) / 4] |= V3D_INT_FRDONE;
			}
			if (irq_enabled && irq_fn)
				irq_fn();
		}
		return;
	}
	if (a == KPROC_GATE)
		kproc_gate = v;
	else if (a == V3D_GATE)
		v3d_gate = v;
	else {
		printf("FAIL write %08x\n", a);
		failures++;
	}
}

static unsigned wrote(uint32_t reg, uint32_t val)
{
	unsigned n = 0;
	for (uint32_t i = 0; i < log_n; i++)
		n += wlog[i].reg == reg && wlog[i].val == val;
	return n;
}

static void layout(void)
{
	CHECK(vc4_pa(VC4_SCRATCH_OFF) == GPU_BASE + 0xa0000u);
	CHECK(vc4_ptr(VC4_RCL_OFF) == vc4_host_pool + VC4_RCL_OFF);
}

static void rcl(void)
{
	uint8_t buf[256];
	uint32_t len = vc4_build_clear_rcl(buf, 0x8aa00000, 128, 128, 0xff123456u);
	CHECK(len == 14 + 3 + 7 + 11 + 4 * 4);
	CHECK(buf[0] == VC4_PACKET_CLEAR_COLORS && buf[1] == 0x56 && buf[4] == 0xff);
	CHECK(buf[14] == VC4_PACKET_TILE_COORDINATES);
	CHECK(buf[17] == VC4_PACKET_STORE_TILE_BUFFER_GENERAL);
	CHECK(buf[24] == VC4_PACKET_TILE_RENDERING_MODE_CONFIG && buf[25] == 0x00 &&
	      buf[28] == 0x8a);
	CHECK(buf[29] == 128 && buf[31] == 128 && buf[33] == 0x04 && buf[34] == 0x00);
	CHECK(buf[len - 1] == VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF);
	CHECK(buf[len - 4] == VC4_PACKET_TILE_COORDINATES && buf[len - 3] == 1 &&
	      buf[len - 2] == 1);
	CHECK(buf[35] == VC4_PACKET_TILE_COORDINATES && buf[38] == VC4_PACKET_STORE_MS_TILE_BUFFER);

	uint8_t big[256];
	CHECK(vc4_build_clear_rcl(big, 0x8aa00000, 320, 320, 0) == 35 + 25 * 4);
	CHECK(vc4_build_clear_rcl(big, 0x8aa00000, 65, 1, 0) == 35 + 2 * 4);
}

static void init_and_clear(void)
{
	fake_reset();
	CHECK(!vc4_ready());
	CHECK(vc4_init());
	CHECK(vc4_ready());
	CHECK(unlocks == 0);
	CHECK(kproc_gate == (GATE_SW | GATE_EN));
	CHECK(v3d_policy && v3d_clock && (v3d_gate & GATE_SW) && (v3d_gate & GATE_EN));
	CHECK(resets_pulsed == 1);
	/* The vendor's reset, in its order. */
	CHECK(log_n == 16);
	CHECK(wlog[0].reg == V3D_CT0CS && wlog[0].val == 0x8000);
	CHECK(wlog[2].reg == V3D_L2CACTL && wlog[2].val == 4);
	CHECK(wlog[3].reg == V3D_L2CACTL && wlog[3].val == 1);
	CHECK(wlog[4].reg == V3D_L2CACTL && wlog[4].val == 4);
	CHECK(wlog[7].reg == V3D_RFC && wlog[8].reg == V3D_BFC);
	CHECK(wlog[9].reg == V3D_SLCACTL && wlog[9].val == 0x0f0f0f0f);
	CHECK(regs[(V3D_BPOA - V3D_BASE) / 4] == GPU_BASE + VC4_OVERFLOW_OFF);
	CHECK(regs[(V3D_BPOS - V3D_BASE) / 4] == VC4_OVERFLOW_SIZE);
	CHECK(regs[(V3D_INTENA - V3D_BASE) / 4] == V3D_INT_ENABLED);
	CHECK(vc4_init());
	CHECK(resets_pulsed == 1);

	CHECK(vc4_clear_selftest());
	uint32_t *px = (uint32_t *)vc4_ptr(VC4_SCRATCH_OFF);
	CHECK(px[0] == 0xff123456u && px[128 * 128 - 1] == 0xff123456u);
	CHECK(wrote(V3D_CT1EA, vc4_pa(VC4_RCL_OFF) + 14 + 3 + 7 + 11 + 16) == 1);
	CHECK(wrote(V3D_CT0EA, 0) == 0 && regs[(V3D_CT0EA - V3D_BASE) / 4] == 0);
	CHECK(regs[(V3D_INTCTL - V3D_BASE) / 4] == 0);

	vc4_suspend();
	CHECK(!vc4_ready() && !v3d_clock && !v3d_policy && !(mm_mask & V3D_POLICY));
	CHECK(wrote(V3D_INTDIS, 0xf) == 1);
	CHECK(unlocks == 0);
	uint32_t n = log_n;
	vc4_suspend();
	CHECK(log_n == n);
	CHECK(!vc4_clear_selftest());
	CHECK(!vc4_submit_cl(0, 0, 1, 2, 10));

	CHECK(vc4_init());
	CHECK(mm_v3d_held && (kproc_gate & (GATE_SW | GATE_EN)) == (GATE_SW | GATE_EN));
	CHECK(vc4_clear_selftest());
	vc4_suspend();
	CHECK(!mm_v3d_held && kproc_gate == 0);
}

static void bad_hardware(void)
{
	fake_reset();
	ident0 = 0x12345678u;
	CHECK(!vc4_init());
	CHECK(!vc4_ready() && !v3d_clock && !v3d_policy && !mm_v3d_held && kproc_gate == 0);
	CHECK(resets_pulsed == 1 && log_n == 0);

	fake_reset();
	mm_switch_running = false;
	mm_switch_obeys = false;
	CHECK(!vc4_init());
	CHECK(!vc4_ready() && !v3d_policy && !mm_v3d_held && kproc_gate == 0 && resets_pulsed == 0);
	CHECK(mm_mask & MM_SWITCH_POLICY);

	fake_reset();
	mm_switch_running = false;
	CHECK(vc4_init());
	CHECK(mm_mask & MM_SWITCH_POLICY && mm_v3d_held);
	vc4_suspend();
	CHECK(!mm_v3d_held && kproc_gate == 0);
}

static void failures_reset_the_v3d(void)
{
	fake_reset();
	CHECK(vc4_init());
	hang = true;
	uint32_t n = log_n;
	CHECK(!vc4_clear_selftest());
	CHECK(log_n > n && wrote(V3D_CT1CS, 0x20) == 1);
	CHECK(vc4_ready());
	hang = false;
	CHECK(vc4_clear_selftest());

	wrong_colour = true;
	CHECK(!vc4_clear_selftest());
	wrong_colour = false;

	/* ERRSTAT is diagnostic-only (neither vendor nor Linux vc4 fails jobs on it);
	 * CTxCS CTERR still fails and resets. */
	regs[(V3D_ERRSTAT - V3D_BASE) / 4] = 0x00003000u;
	CHECK(vc4_clear_selftest());
	regs[(V3D_ERRSTAT - V3D_BASE) / 4] = 0;
	regs[(V3D_CT1CS - V3D_BASE) / 4] = V3D_CTCS_ERR;
	CHECK(!vc4_clear_selftest());
	regs[(V3D_CT1CS - V3D_BASE) / 4] = 0;

	/* A list the fake cannot walk stands for the V3D running out of memory or erring. */
	uint32_t rcl = vc4_pa(VC4_RCL_OFF);
	memset(vc4_ptr(VC4_RCL_OFF), 0xff, 16);
	CHECK(!vc4_submit_cl(0, 0, rcl, rcl + 16, 10));
	CHECK(vc4_submit_cl(rcl, rcl, rcl, rcl, 10));
	CHECK(vc4_clear_selftest());
	vc4_suspend();
}

int main(void)
{
	vc4_host_pool = aligned_alloc(4096, GPU_SIZE);
	memset(vc4_host_pool, 0, GPU_SIZE);
	layout();
	rcl();
	init_and_clear();
	bad_hardware();
	failures_reset_the_v3d();
	free(vc4_host_pool);
	if (failures) {
		printf("%d failures\n", failures);
		return 1;
	}
	printf("vc4: ok\n");
	return 0;
}
