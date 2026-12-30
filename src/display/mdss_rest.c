/* The SDA429W's display hardware at rest between frames, as the vendor's idle
 * power collapse leaves it: the lanes in the stop state, not in ULPS, the DSI
 * PLL and the link clocks off, then the DSI PHY clamped so the lanes hold
 * their state, the MDSS clocks off and its power domain collapsed. The PHY's
 * regulators stay on: one of them also feeds the eMMC. */
#include "asteroid.h"
#include "display/display.h"
#include "display/dsi_phy_12nm.h"
#include "display/mdp3.h"
#include "display/mdss_rest.h"

#define LANES_STOPPED (BIT(4) | BIT(0)) /* the clock lane and data lane 0 */

#define VBIF                (chip->mdp5 + chip->mdp5_blocks.vbif)
#define VBIF_CLKON          (VBIF + 0x004)
#define VBIF_AXI_HALT_CTRL0 (VBIF + 0x208)
#define VBIF_AXI_HALT_CTRL1 (VBIF + 0x20c)
#define VBIF_HALT_US        16000

#define CLAMP_CLOCK_LANE BIT(9)
#define CLAMP_DATA0      7 /* two bits a wire, down from this one */
#define CLAMP_EN         BIT(15)
/* DSI controllers from 1.4 on have the PHY's reset mask in the clamp
 * register, but not 1.4.2. */
#define CLAMP_RESET_MASK BIT(30)
#define DSI_REV_1_4      0x10040000u
#define DSI_REV_STEP     0xffffu

#define PLL_TRIES 3

/* The registers the power domain loses, by block, in the order they are
 * written back. All of them are the vendor's: other addresses may hang the
 * bus. Status, interrupt and trigger registers are left out. */
static const uint16_t vbif_regs[] = { 0x004, 0x020, 0x024, 0x028, 0x02c, 0x0ac,
				      0x0b0, 0x0b4, 0x0c0, 0x0c4, 0x0d0 };
static const uint16_t top_regs[] = { 0x004, 0x178, 0x17c, 0x180, 0x184, 0x190, 0x1e0,
				     0x2ac, 0x2b4, 0x2bc, 0x2e0, 0x3a8, 0x3b0, 0x3b8 };
static const uint16_t pipe_regs[] = { 0x000, 0x004, 0x008, 0x00c, 0x010, 0x014, 0x024, 0x030,
				      0x034, 0x038, 0x03c, 0x048, 0x050, 0x054, 0x058, 0x060,
				      0x064, 0x068, 0x06c, 0x0b4, 0x100, 0x104, 0x108, 0x110,
				      0x114, 0x118, 0x120, 0x124, 0x128, 0x130, 0x134, 0x150 };
/* Only the VIG pipe has a scaler. */
static const uint16_t scaler_regs[] = { 0x204, 0x210, 0x214, 0x218, 0x21c, 0x220, 0x224 };
static const uint16_t mixer_regs[] = { 0x000, 0x004, 0x008, 0x010, 0x020, 0x024, 0x028, 0x050,
				       0x054, 0x058, 0x080, 0x084, 0x088, 0x0b0, 0x0b4, 0x0b8 };
static const uint16_t ctl_regs[] = { 0x000, 0x014, 0x020, 0x040 };
static const uint16_t intf_regs[] = { 0x004, 0x090 };
/* The tear check is enabled last, and so is the DSI controller. */
static const uint16_t pingpong_regs[] = { 0x004, 0x008, 0x00c, 0x010, 0x018,
					  0x01c, 0x020, 0x024, 0x030, 0x000 };
static const uint16_t dsi_regs[] = { 0x03c, 0x040, 0x044, 0x050, 0x058, 0x05c, 0x060,
				     0x064, 0x084, 0x0ac, 0x0b0, 0x0bc, 0x0c4, 0x0cc,
				     0x10c, 0x11c, 0x194, 0x1b8, 0x004 };

#define BLOCKS 9

struct reg_block {
	uint32_t base;
	const uint16_t *regs;
	unsigned count;
};

static uint32_t kept[ARRAY_SIZE(vbif_regs) + ARRAY_SIZE(top_regs) + ARRAY_SIZE(pipe_regs) +
		     ARRAY_SIZE(scaler_regs) + ARRAY_SIZE(mixer_regs) + ARRAY_SIZE(ctl_regs) +
		     ARRAY_SIZE(intf_regs) + ARRAY_SIZE(pingpong_regs) + ARRAY_SIZE(dsi_regs)];

static enum mdss_rest_stage stage = MDSS_REST_GDSC, rested;
static uint32_t kept_pipe, kept_flush;
static bool logged_refusal;

static void copy_regs(bool restore)
{
	const struct reg_block blocks[BLOCKS] = {
		{ VBIF, vbif_regs, ARRAY_SIZE(vbif_regs) },
		{ MDP5_BLOCK(top), top_regs, ARRAY_SIZE(top_regs) },
		{ kept_pipe, pipe_regs, ARRAY_SIZE(pipe_regs) },
		{ kept_pipe, scaler_regs,
		  kept_pipe == MDP_PIPE_VIG0 ? ARRAY_SIZE(scaler_regs) : 0 },
		{ MDP_LM0, mixer_regs, ARRAY_SIZE(mixer_regs) },
		{ MDP_CTL0, ctl_regs, ARRAY_SIZE(ctl_regs) },
		{ MDP_INTF1, intf_regs, ARRAY_SIZE(intf_regs) },
		{ MDP_PP0, pingpong_regs, ARRAY_SIZE(pingpong_regs) },
		{ DSI0_BASE, dsi_regs, ARRAY_SIZE(dsi_regs) },
	};
	uint32_t *value = kept;
	for (unsigned i = 0; i < BLOCKS; i++) {
		for (unsigned j = 0; j < blocks[i].count; j++, value++) {
			if (restore)
				writel(*value, blocks[i].base + blocks[i].regs[j]);
			else
				*value = readl(blocks[i].base + blocks[i].regs[j]);
		}
	}
	dsb();
}

static uint32_t read_clamp_bits(void)
{
	unsigned wire = readl(DSI_LANE_SWAP) & 3;
	return CLAMP_CLOCK_LANE | BIT(CLAMP_DATA0 - 2 * wire);
}

/* Keeps the reset that comes with the power domain from the PHY. The vendor
 * sets it once and leaves it. */
static void mask_phy_reset(void)
{
	uint32_t rev = readl(DSI_HW_REV);
	if (rev >= DSI_REV_1_4 && (rev & DSI_REV_STEP) != 2)
		writel(readl(MMSS_DSI_CLAMP) | CLAMP_RESET_MASK, MMSS_DSI_CLAMP);
	else
		writel(1, MMSS_DSI_PHY_RESET);
	dsb();
}

/* The clamps have no clock of their own on this chip. */
static void clamp_lanes(void)
{
	uint32_t clamp = readl(MMSS_DSI_CLAMP) | read_clamp_bits();
	writel(clamp, MMSS_DSI_CLAMP);
	writel(clamp | CLAMP_EN, MMSS_DSI_CLAMP);
	dsb();
}

static void unclamp_lanes(void)
{
	writel(readl(MMSS_DSI_CLAMP) & ~(read_clamp_bits() | CLAMP_EN), MMSS_DSI_CLAMP);
	dsb();
}

static bool halt_bus(void)
{
	uint32_t clocks = readl(VBIF_CLKON);
	writel(1, VBIF_CLKON);
	writel(1, VBIF_AXI_HALT_CTRL0);
	if (reg_wait(VBIF_AXI_HALT_CTRL1, BIT(0), BIT(0), VBIF_HALT_US))
		return true;
	log_printf("display: memory port does not halt, %08lx\n", readl(VBIF_AXI_HALT_CTRL1));
	writel(0, VBIF_AXI_HALT_CTRL0);
	writel(clocks, VBIF_CLKON);
	return false;
}

static void collapse(void)
{
	if (!halt_bus())
		return;
	mask_phy_reset();
	clamp_lanes();
	display_set_clock(MDSS_VSYNC_CBCR, false);
	display_set_clock(MDSS_MDP_CBCR, false);
	display_set_clock(MDSS_AXI_CBCR, false);
	display_set_clock(MDSS_AHB_CBCR, false);
	rested = MDSS_REST_GDSC;
	if (!display_set_powered(false))
		log_printf("display: power domain stays on, %08lx\n", readl(MDP_GDSCR));
}

static void restore(void)
{
	if (!display_set_powered(true))
		reboot_fatal("display: power domain stays off");
	delay_us(2);
	display_set_clock(MDSS_AHB_CBCR, true);
	display_set_clock(MDSS_AXI_CBCR, true);
	display_set_clock(MDSS_MDP_CBCR, true);
	display_set_clock(MDSS_VSYNC_CBCR, true);
	int ret = scm_restore_sec_cfg(1, 0);
	if (ret) {
		log_printf("display: secure config not restored (%d)\n", ret);
		reboot_fatal("display: no secure config");
	}
	/* Still set if the domain did not go off. */
	writel(0, VBIF_AXI_HALT_CTRL0);
	copy_regs(true);
	writel(kept_flush | CTL_FLUSH_LM0 | CTL_FLUSH_CTL, MDP_CTL0 + CTL_FLUSH);
	unclamp_lanes();
	/* The vendor sets the PHY up after its clamps are gone. */
	dsi_phy_12nm_restore();
}

enum mdss_rest_stage mdss_rest_get_stage(void)
{
	return stage;
}

bool mdss_rest_enter(uint32_t pipe_base, uint32_t pipe_flush)
{
	if (!reg_wait(DSI_STATUS, DSI_STATUS_MDP_BUSY, 0, 1000) ||
	    !reg_wait(DSI_LANE_STATUS, LANES_STOPPED, LANES_STOPPED, 1000)) {
		if (!logged_refusal)
			log_printf("display: DSI busy, status %08lx lanes %08lx, not resting\n",
				   readl(DSI_STATUS), readl(DSI_LANE_STATUS));
		logged_refusal = true;
		return false;
	}
	bool deep = stage == MDSS_REST_GDSC;
	if (deep) {
		kept_pipe = pipe_base;
		kept_flush = pipe_flush;
		copy_regs(false);
		if (!dsi_phy_12nm_save()) {
			log_printf("display: DSI PHY does not read back, no power collapse\n");
			stage = MDSS_REST_CLOCKS;
			deep = false;
		}
	}
	dsi_phy_12nm_disable_drivers();
	display_set_clock(MDSS_BYTE0_CBCR, false);
	display_set_clock(MDSS_PCLK0_CBCR, false);
	dsi_phy_12nm_stop_pll();
	display_set_clock(MDSS_ESC0_CBCR, false);
	rested = MDSS_REST_CLOCKS;
	if (deep)
		collapse();
	return true;
}

bool mdss_rest_is_collapsed(void)
{
	return rested == MDSS_REST_GDSC && !(readl(MDP_GDSCR) & MDP_GDSCR_PWR_ON);
}

static void start_pll(void)
{
	for (unsigned i = 0; i < PLL_TRIES; i++)
		if (dsi_phy_12nm_start_pll())
			return;
	reboot_fatal("display: DSI PLL not locked");
}

void mdss_rest_leave(void)
{
	if (rested == MDSS_REST_OFF)
		return;
	if (rested == MDSS_REST_GDSC)
		restore();
	display_set_clock(MDSS_ESC0_CBCR, true);
	start_pll();
	display_set_clock(MDSS_BYTE0_CBCR, true);
	display_set_clock(MDSS_PCLK0_CBCR, true);
	dsi_phy_12nm_enable_drivers();
	rested = MDSS_REST_OFF;
}
