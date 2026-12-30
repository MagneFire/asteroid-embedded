/* The SDA429W's display at rest: the 12 nm PHY's sequences, and that no
 * register is touched while its clock, its power or the secure world would
 * make that hang the bus. */
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "display/display.c"
#include "display/dsi_phy_12nm.h"

#define PHY    (chip_429.dsi + 0x400)
#define CLAMP  (chip_429.mmss_misc + 0x20)
#define RESET  (chip_429.mmss_misc + 0x24)
#define CLOCKS (chip_429.mdss_clocks)
#define PIPE0  (chip_429.mdp5 + chip_429.mdp5_blocks.vig0)
#define VBIF   (chip_429.mdp5 + chip_429.mdp5_blocks.vbif)

#define MDSS_SIZE 0x100000u
#define REGS      1024
#define TRACE     2048

static const struct board test_board = { .name = "test" };
const struct board *board = &test_board;
uint32_t phys_offset;

static struct {
	uint32_t address, value;
} regs[REGS], trace[TRACE];

static unsigned reg_count, trace_count, bad_accesses;
static uint32_t clock_us, delayed_us;
static bool secured, pll_locks, bus_halts, domain_sticks;
static int secure_result;
static unsigned failing_locks, lock_tries;
static const char *fatal_reason;
static jmp_buf fatal;

static uint32_t *reg_at(uint32_t address)
{
	for (unsigned i = 0; i < reg_count; i++)
		if (regs[i].address == address)
			return &regs[i].value;
	if (reg_count == REGS)
		abort();
	regs[reg_count].address = address;
	regs[reg_count].value = 0;
	return &regs[reg_count++].value;
}

static bool in_mdss(uint32_t address)
{
	return address >= chip_429.mdp5 && address < chip_429.mdp5 + MDSS_SIZE;
}

static bool pll_is_running(void)
{
	return pll_locks && !failing_locks && *reg_at(PHY + 0x3f0) == 0xc9 &&
	       !(*reg_at(PHY + 0x034) & 3);
}

static bool is_clock(uint32_t address)
{
	return address > CLOCKS.gdscr && address <= CLOCKS.esc0;
}

static void check_access(uint32_t address)
{
	bool known = in_mdss(address) || address == CLAMP || address == RESET ||
		     address == CLOCKS.gdscr || is_clock(address);
	bool reachable = !in_mdss(address) ||
			 (secured && !(*reg_at(CLOCKS.gdscr) & 1) && (*reg_at(CLOCKS.ahb) & 1));
	if (!known || !reachable) {
		printf("access to %08x: %s\n", (unsigned)address, known ? "hangs" : "unknown");
		bad_accesses++;
	}
}

uint32_t readl(uint32_t address)
{
	check_access(address);
	uint32_t value = *reg_at(address);
	if (is_clock(address) || address == CLOCKS.gdscr) {
		bool enabled = (value & 1) == (address != CLOCKS.gdscr);
		bool off_bit = is_clock(address) ? !enabled : enabled || domain_sticks;
		return (value & ~BIT(31)) | (off_bit ? BIT(31) : 0);
	}
	if (address == PHY + 0x3e0)
		return pll_is_running() ? BIT(1) : 0;
	if (address == VBIF + 0x20c)
		return bus_halts ? *reg_at(VBIF + 0x208) : 0;
	return value;
}

void writel(uint32_t value, uint32_t address)
{
	check_access(address);
	if (trace_count == TRACE)
		abort();
	trace[trace_count].address = address;
	trace[trace_count++].value = value;
	if ((address == CLOCKS.byte0 || address == CLOCKS.pclk0) && (value & 1))
		CHECK(!pll_locks || pll_is_running());
	if (address == chip_429.dsi + 0x120) {
		*reg_at(address) &= ~value;
		return;
	}
	/* Counts down as the next try starts, so the earlier ones time out. */
	if (address == PHY + 0x3f0 && value == 0x49 && failing_locks && lock_tries++)
		failing_locks--;
	*reg_at(address) = is_clock(address) || address == CLOCKS.gdscr ? value & ~BIT(31) : value;
	if (address == CLOCKS.gdscr && (value & 1) && !domain_sticks) {
		secured = false;
		for (unsigned i = 0; i < reg_count; i++)
			if (in_mdss(regs[i].address))
				regs[i].value = 0;
	}
}

void dsb(void)
{
}

uint32_t time_us(void)
{
	return ++clock_us;
}

uint32_t time_ms(void)
{
	return clock_us / 1000;
}

void delay_us(uint32_t duration_us)
{
	clock_us += duration_us;
	delayed_us += duration_us;
}

int scm_restore_sec_cfg(uint32_t device, uint32_t bank)
{
	CHECK(device == 1 && bank == 0);
	CHECK((*reg_at(CLOCKS.ahb) & 1) && (*reg_at(CLOCKS.axi) & 1) && (*reg_at(CLOCKS.mdp) & 1));
	secured = !secure_result;
	return secure_result;
}

void reboot_fatal(const char *what)
{
	fatal_reason = what;
	longjmp(fatal, 1);
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	CHECK(!"regulator");
	return 0;
}

int regulator_disable(uint32_t regulator)
{
	CHECK(!"regulator");
	return 0;
}

void dcache_clean_range(const void *addr, uint32_t size)
{
}

void gpio_set(unsigned gpio, unsigned value)
{
}

void mdp3_splash_size(uint32_t *w, uint32_t *h)
{
}

bool mdp3_init(void)
{
	return false;
}

bool mdp3_wait(void (*idle)(void), uint32_t *waited_us)
{
	return true;
}

void mdp3_kick(const uint32_t *buf)
{
}

uint32_t mdp3_take_vsync_bits(void)
{
	return 0;
}

bool mdp3_rest(void)
{
	return true;
}

void mdp3_active(void)
{
}

static int find_write(uint32_t address, uint32_t value)
{
	for (unsigned i = 0; i < trace_count; i++)
		if (trace[i].address == address && trace[i].value == value)
			return (int)i;
	return -1;
}

static unsigned count_writes(uint32_t address, uint32_t value)
{
	unsigned count = 0;
	for (unsigned i = 0; i < trace_count; i++)
		count += trace[i].address == address && trace[i].value == value;
	return count;
}

static bool is_untouched(uint32_t address)
{
	for (unsigned i = 0; i < trace_count; i++)
		if (trace[i].address == address)
			return false;
	return true;
}

static bool has_phy_writes(const uint32_t (*expected)[2], unsigned count)
{
	unsigned found = 0;
	for (unsigned i = 0; i < trace_count && found < count; i++)
		if (trace[i].address == PHY + expected[found][0] &&
		    trace[i].value == expected[found][1])
			found++;
	return found == count;
}

static void clear_trace(void)
{
	trace_count = 0;
	delayed_us = 0;
}

/* All of the vendor's but the status and the system control. */
static const uint16_t phy_regs[] = {
	0x014, 0x018, 0x034, 0x038, 0x03c, 0x044, 0x048, 0x04c, 0x050, 0x054, 0x058, 0x05c, 0x060,
	0x064, 0x06c, 0x070, 0x074, 0x07c, 0x0c0, 0x0d4, 0x100, 0x110, 0x114, 0x140, 0x154, 0x180,
	0x188, 0x18c, 0x190, 0x194, 0x1c0, 0x1c8, 0x1cc, 0x1d0, 0x200, 0x214, 0x240, 0x254, 0x280,
	0x28c, 0x290, 0x2e4, 0x2e8, 0x328, 0x360, 0x364, 0x368, 0x36c, 0x370, 0x374, 0x394, 0x398,
	0x39c, 0x3a0, 0x3a4, 0x3a8, 0x3ac, 0x3b0, 0x3b4, 0x3b8, 0x3e8, 0x3f8, 0x3fc
};

/* The bootloader's picture on VIG_0, with a value of its own in every
 * register of the display that may be lost. */
static void start_display(void)
{
	reg_count = 0;
	resting = dsi_pending = kicked = false;
	secured = pll_locks = bus_halts = true;
	failing_locks = lock_tries = 0;
	domain_sticks = false;
	secure_result = 0;
	pipe = (struct mdp5_pipe){ "VIG_0", PIPE0, CTL_FLUSH_VIG0, CTL_LAYER_VIG0_SHIFT };
	*reg_at(CLOCKS.gdscr) = 0;
	const uint32_t clocks[] = { CLOCKS.ahb,   CLOCKS.axi,   CLOCKS.mdp, CLOCKS.vsync,
				    CLOCKS.pclk0, CLOCKS.byte0, CLOCKS.esc0 };
	for (unsigned i = 0; i < ARRAY_SIZE(clocks); i++)
		*reg_at(clocks[i]) = 1;
	for (unsigned i = 0; i < ARRAY_SIZE(phy_regs); i++)
		*reg_at(PHY + phy_regs[i]) = 0x80 | (phy_regs[i] >> 2 & 0x7f);
	*reg_at(PHY + 0x034) = 0;
	*reg_at(PHY + 0x394) = 0x67;
	*reg_at(PHY + 0x3f0) = 0xc9;
	*reg_at(PHY + 0x3f8) = 0x45;
	*reg_at(PHY + 0x3fc) = 0x85;
	*reg_at(PIPE0 + 0x14) = 0x85000000;
	*reg_at(PIPE0 + 0x210) = 0x200000;
	*reg_at(MDP_PP0) = 1;
	*reg_at(MDP_PP0 + 0x04) = 0x1803f8;
	*reg_at(MDP_CTL0 + 0x14) = 0x21f20;
	*reg_at(VBIF + 0x0d0) = 0x20;
	*reg_at(chip_429.dsi) = 0x10040002;
	*reg_at(chip_429.dsi + 0x004) = 0x115;
	*reg_at(chip_429.dsi + 0x0a8) = 0x1f1f;
	*reg_at(chip_429.dsi + 0x11c) = 0x23f;
	*reg_at(chip_429.dsi + 0x1b8) = 0x10000;
	*reg_at(CLAMP) = 0;
	*reg_at(RESET) = 0;
	clear_trace();
}

static uint32_t before[REGS];

static void remember(void)
{
	for (unsigned i = 0; i < reg_count; i++)
		before[i] = regs[i].value;
}

/* Whether everything reads as before, but what the lost power leaves to
 * the next frame. */
static bool is_back(unsigned count)
{
	bool same = true;
	for (unsigned i = 0; i < count; i++) {
		uint32_t address = regs[i].address;
		if (address == RESET || address == MDP_CTL0 + CTL_FLUSH ||
		    address == chip_429.dsi || address == chip_429.dsi + 0x0a8 ||
		    address == VBIF + 0x208)
			continue;
		if (regs[i].value != before[i]) {
			printf("%08x: %08x, was %08x\n", (unsigned)address, (unsigned)regs[i].value,
			       (unsigned)before[i]);
			same = false;
		}
	}
	return same;
}

static void test_clocks(void)
{
	static const uint32_t stop[][2] = {
		{ 0x0c0, 0 }, { 0x100, 0 },    { 0x140, 0 },    { 0x200, 0 },
		{ 0x240, 0 }, { 0x394, 0x27 }, { 0x3f8, 0x44 }, { 0x034, 2 },
	};
	static const uint32_t start[][2] = {
		{ 0x034, 0 },    { 0x3f0, 0x49 }, { 0x3f0, 0xc9 }, { 0x3f8, 0x45 },
		{ 0x394, 0x67 }, { 0x0c0, 0xb0 }, { 0x240, 0x90 },
	};
	start_display();
	remember();
	unsigned count = reg_count;
	CHECK(!display_rest() && resting);
	CHECK(has_phy_writes(stop, ARRAY_SIZE(stop)) && delayed_us == 3);
	CHECK(!(*reg_at(CLOCKS.byte0) & 1) && !(*reg_at(CLOCKS.pclk0) & 1) &&
	      !(*reg_at(CLOCKS.esc0) & 1));
	CHECK((*reg_at(CLOCKS.ahb) & 1) && (*reg_at(CLOCKS.mdp) & 1));
	CHECK(is_untouched(CLOCKS.gdscr) && is_untouched(CLAMP) && is_untouched(RESET));
	unsigned writes = trace_count;
	CHECK(!display_rest() && trace_count == writes);

	clear_trace();
	*reg_at(chip_429.dsi + 0x120) = BIT(16) | BIT(4);
	display_active();
	CHECK(!resting && has_phy_writes(start, ARRAY_SIZE(start)));
	int cleared = find_write(chip_429.dsi + 0x120, BIT(16));
	CHECK(cleared >= 0 && cleared < find_write(PHY + 0x3f0, 0x49));
	CHECK(*reg_at(chip_429.dsi + 0x120) == BIT(4));
	CHECK(is_back(count));
}

static void test_collapse(void)
{
	start_display();
	remember();
	unsigned count = reg_count;
	CHECK(display_rest() && resting);
	unsigned writes = trace_count;
	CHECK(display_rest() && trace_count == writes);
	CHECK((*reg_at(CLOCKS.gdscr) & 1) && !(*reg_at(CLOCKS.ahb) & 1));
	CHECK(*reg_at(CLAMP) == (BIT(15) | BIT(9) | BIT(7)) && *reg_at(RESET) == 1);
	int halted = find_write(VBIF + 0x208, 1), clamped = find_write(CLAMP, BIT(9) | BIT(7)),
	    applied = find_write(CLAMP, BIT(15) | BIT(9) | BIT(7));
	CHECK(find_write(PHY + 0x034, 2) < halted && halted < clamped && clamped < applied);
	CHECK(applied < find_write(CLOCKS.gdscr, BIT(31) | 1));

	clear_trace();
	display_active();
	CHECK(!resting && is_back(count));
	int enabled = find_write(chip_429.dsi + 0x004, 0x115), released = find_write(CLAMP, 0);
	CHECK(find_write(chip_429.dsi + 0x11c, 0x23f) < enabled && enabled < released);
	CHECK(find_write(MDP_PP0 + 0x04, 0x1803f8) < find_write(MDP_PP0, 1));
	CHECK(released < find_write(PHY + 0x3fc, 0x85));
	CHECK(find_write(PHY + 0x3fc, 0x85) < find_write(PHY + 0x3f0, 0x49));
	/* The PLL's output stays off until it has locked. */
	CHECK(find_write(PHY + 0x394, 0x27) < find_write(PHY + 0x3f0, 0xc9));
	CHECK(find_write(PHY + 0x3f0, 0xc9) < find_write(PHY + 0x394, 0x67));
	CHECK(find_write(MDP_CTL0 + CTL_FLUSH, CTL_FLUSH_VIG0 | CTL_FLUSH_LM0 | CTL_FLUSH_CTL) >=
	      0);
}

/* The other pipes have no scaler to keep. */
static void test_rgb_pipe(void)
{
	start_display();
	pipe.base = MDP_PIPE_RGB0;
	pipe.flush = CTL_FLUSH_RGB0;
	display_rest();
	display_active();
	CHECK(is_untouched(MDP_PIPE_RGB0 + 0x210) && is_untouched(PIPE0 + 0x210));
	CHECK(!is_untouched(MDP_PIPE_RGB0 + 0x14));
}

static void test_reset_mask(void)
{
	start_display();
	*reg_at(chip_429.dsi) = 0x10040001;
	display_rest();
	CHECK(*reg_at(CLAMP) == (BIT(30) | BIT(15) | BIT(9) | BIT(7)));
	CHECK(is_untouched(RESET));
	display_active();
	CHECK(*reg_at(CLAMP) == BIT(30));
}

static void test_refusals(void)
{
	/* A lane still sending. */
	start_display();
	*reg_at(chip_429.dsi + 0x0a8) = 0x10;
	CHECK(!display_rest() && !resting && !trace_count);

	/* A memory port that does not halt keeps the power domain on. */
	start_display();
	bus_halts = false;
	CHECK(!display_rest() && !display_rest());
	CHECK(resting && is_untouched(CLOCKS.gdscr) && is_untouched(CLAMP));
	CHECK(!*reg_at(VBIF + 0x208) && !*reg_at(VBIF + 0x004));
	display_active();
	CHECK(!resting);

	/* A domain that stays on comes back with its memory port running. */
	start_display();
	domain_sticks = true;
	CHECK(!display_rest() && resting && !display_rest());
	display_active();
	CHECK(!resting && !*reg_at(VBIF + 0x208) && !*reg_at(CLAMP));
}

/* A PHY that cannot be read keeps the power domain on from then on. */
static void test_unreadable_phy(void)
{
	start_display();
	*reg_at(PHY + 0x3fc) = 0;
	CHECK(!display_rest());
	CHECK(resting && is_untouched(CLOCKS.gdscr));
	CHECK(mdss_rest_get_stage() == MDSS_REST_CLOCKS);
	display_active();
}

static void test_no_lock(void)
{
	start_display();
	display_rest();
	pll_locks = false;
	uint32_t start = clock_us;
	CHECK(!dsi_phy_12nm_start_pll());
	CHECK(clock_us - start > 15000 && clock_us - start < 16000);
	CHECK(find_write(PHY + 0x394, 0x67) < 0);
	clear_trace();
	pll_locks = true;
	display_active();
	CHECK(!resting && mdss_rest_get_stage() == MDSS_REST_CLOCKS);
}

static void test_lock_retry(void)
{
	start_display();
	display_rest();
	failing_locks = 2;
	display_active();
	CHECK(!resting && count_writes(PHY + 0x3f0, 0xc9) == 3);
}

/* Three failed locks reset the watch with the link clocks still off. */
static void test_never_locks(void)
{
	start_display();
	display_rest();
	CHECK(resting);
	clear_trace();
	pll_locks = false;
	fatal_reason = NULL;
	bool stopped = setjmp(fatal);
	if (!stopped)
		display_active();
	CHECK(stopped && fatal_reason && !strcmp(fatal_reason, "display: DSI PLL not locked"));
	CHECK(count_writes(PHY + 0x3f0, 0xc9) == 3);
	CHECK(is_untouched(CLOCKS.byte0) && is_untouched(CLOCKS.pclk0));
	CHECK(is_untouched(PHY + 0x0c0));
	pll_locks = true;
	display_active();
	CHECK(!resting);
}

static void test_no_secure_config(void)
{
	start_display();
	display_rest();
	secure_result = -EIO;
	bool stopped = setjmp(fatal);
	if (!stopped)
		display_active();
	CHECK(stopped);
	secure_result = 0;
	display_active();
}

/* A display the bootloader left off has no registers to keep. */
static void test_no_pipe(void)
{
	start_display();
	pipe.base = 0;
	CHECK(!display_rest() && !resting && !trace_count);
}

static void test_other_chip(void)
{
	chip = &chip_8026;
	CHECK(MMSS_DSI_CLAMP == 0xfd828014 && MMSS_DSI_PHY_RESET == 0xfd828108);
	chip = &chip_429;
	CHECK(!chip_429.mdss_clocks.misc_ahb);
}

int main(void)
{
	chip = &chip_429;
	CHECK(mdss_rest_get_stage() == MDSS_REST_GDSC);
	test_collapse();
	test_rgb_pipe();
	test_reset_mask();
	test_refusals();
	test_no_secure_config();
	test_no_pipe();
	test_other_chip();
	CHECK(mdss_rest_get_stage() == MDSS_REST_GDSC);
	test_lock_retry();
	test_never_locks();
	/* From here on the display only rests its clocks. */
	test_unreadable_phy();
	test_clocks();
	test_no_lock();
	test_lock_retry();
	test_never_locks();
	CHECK(!bad_accesses);
	printf("dsi_phy_12nm_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
