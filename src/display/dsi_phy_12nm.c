/* The SDA429W's 12 nm DSI PHY with its PLL: stopping, locking again, and the
 * settings that are lost with the MDSS power domain. The sequences and waits
 * are the vendor's. */
#include "asteroid.h"
#include "display/dsi_phy_12nm.h"

#define PHY(off) (DSI0_BASE + 0x400 + (off))

#define PLL_POWERUP_CTRL 0x034
#define PLL_ONPLL_OVR    BIT(0)
#define PLL_ONPLL_OVR_EN BIT(1)
#define PLL_LOCK_FILTER  0x054
#define SSC0             0x394
#define SSC0_GP_CLK_EN   BIT(6)
#define STAT0            0x3e0
#define STAT0_LOCKED     BIT(1)
#define SYS_CTRL         0x3f0
#define PLL_CTRL         0x3f8
#define PLL_CTRL_CLK_SEL 0x03
#define REQ_DLY          0x3fc

#define LOCK_TIMEOUT_US 15000

/* In the order they are written back: the PHY's configuration clock, its
 * clock and data lane timings, its lane control, then the PLL. */
static const uint16_t setting_regs[] = {
	0x3e8,    0x188,
	0x18c,    0x194,
	0x180,    0x190,
	0x1c8,    0x1cc,
	0x1c0,    0x1d0,
	0x014,    0x018,
	0x3fc,    0x114,
	0x154,    0x214,
	0x254,    0x0d4,
	PLL_CTRL, 0x28c,
	0x110,    0x290,
	0x328,    0x064,
	0x060,    0x2e8,
	0x05c,    0x038,
	0x03c,    0x04c,
	0x07c,    0x044,
	0x280,    0x050,
	0x2e4,    0x054,
	0x058,    0x06c,
	0x074,    0x048,
	0x070,    0x3b8,
	SSC0,     0x3b0,
	0x3b4,    0x398,
	0x39c,    0x3a0,
	0x3a4,    0x3a8,
	0x3ac,    0x360,
	0x364,    0x368,
	0x36c,    0x370,
	0x374,    PLL_POWERUP_CTRL,
};
static uint8_t settings[ARRAY_SIZE(setting_regs)];

/* The clock lane, then data lanes 0 to 3. */
static const uint16_t driver_regs[] = { 0x0c0, 0x100, 0x140, 0x200, 0x240 };
static uint8_t drivers[ARRAY_SIZE(driver_regs)];

bool dsi_phy_12nm_save(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(setting_regs); i++) {
		uint32_t value = readl(PHY(setting_regs[i]));
		if (setting_regs[i] == SSC0)
			value &= ~SSC0_GP_CLK_EN;
		if (setting_regs[i] == PLL_POWERUP_CTRL)
			value &= ~(PLL_ONPLL_OVR | PLL_ONPLL_OVR_EN);
		settings[i] = (uint8_t)value;
	}
	/* The vendor never sets either to 0. */
	return readl(PHY(REQ_DLY)) && readl(PHY(PLL_LOCK_FILTER));
}

void dsi_phy_12nm_restore(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(setting_regs); i++)
		writel(settings[i], PHY(setting_regs[i]));
	dsb();
}

void dsi_phy_12nm_disable_drivers(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(driver_regs); i++) {
		drivers[i] = (uint8_t)readl(PHY(driver_regs[i]));
		writel(0, PHY(driver_regs[i]));
	}
	dsb();
}

void dsi_phy_12nm_enable_drivers(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(driver_regs); i++)
		writel(drivers[i], PHY(driver_regs[i]));
	dsb();
}

static void write_and_wait(uint32_t value, uint32_t reg, uint32_t wait_us)
{
	writel(value, PHY(reg));
	dsb();
	delay_us(wait_us);
}

void dsi_phy_12nm_stop_pll(void)
{
	write_and_wait(readl(PHY(SSC0)) & ~SSC0_GP_CLK_EN, SSC0, 1);
	write_and_wait(readl(PHY(PLL_CTRL)) & ~PLL_CTRL_CLK_SEL, PLL_CTRL, 1);
	write_and_wait((readl(PHY(PLL_POWERUP_CTRL)) & ~PLL_ONPLL_OVR) | PLL_ONPLL_OVR_EN,
		       PLL_POWERUP_CTRL, 1);
}

int dsi_phy_12nm_start_pll(void)
{
	/* Set by the stop, and an error once the PLL runs. */
	if (readl(DSI_CLK_STATUS) & DSI_CLK_STATUS_PLL_UNLOCKED)
		writel(DSI_CLK_STATUS_PLL_UNLOCKED, DSI_CLK_STATUS);
	write_and_wait(readl(PHY(PLL_POWERUP_CTRL)) & ~(PLL_ONPLL_OVR | PLL_ONPLL_OVR_EN),
		       PLL_POWERUP_CTRL, 1);
	write_and_wait(0x49, SYS_CTRL, 5);
	write_and_wait(0xc9, SYS_CTRL, 50);
	if (!reg_wait(PHY(STAT0), STAT0_LOCKED, STAT0_LOCKED, LOCK_TIMEOUT_US))
		return -ETIMEDOUT;
	delay_us(1);
	write_and_wait(readl(PHY(PLL_CTRL)) | 1, PLL_CTRL, 1);
	writel(readl(PHY(SSC0)) | SSC0_GP_CLK_EN, PHY(SSC0));
	dsb();
	return 0;
}
