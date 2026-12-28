/* The BCM23550's USB block: the Synopsys controller behind the PHY in
 * the chip, with a glue block between them that powers the PHY, holds
 * its resets and shows VBUS as the PMU drives it on the STAT lines. The
 * PHY comes up as the bootloader brings it up, after what the vendor's
 * driver sets once at its start. Unplugged, the PHY is off as the
 * vendor's driver leaves it and the block's clock gated. */
#include "asteroid.h"
#include "tusb.h"
#include "usb/usb_port.h"

#define DWC2_GAHBCFG    (DWC2_BASE + 0x008)
#define DWC2_GRSTCTL    (DWC2_BASE + 0x010)
#define DWC2_GSNPSID    (DWC2_BASE + 0x040)
#define DWC2_GHWCFG(n)  (DWC2_BASE + 0x040 + 4 * (n))
#define DWC2_DCTL       (DWC2_BASE + 0x804)
#define DWC2_PCGCCTL    (DWC2_BASE + 0xe00)
#define GAHBCFG_GINT    BIT(0)
#define GRSTCTL_CSFTRST BIT(0)
#define GRSTCTL_AHBIDLE BIT(31)
#define DCTL_SDIS       BIT(1)
#define CORE_RESET_US   10000

#define OTGCTL              (HSOTGCTRL_BASE + 0x00)
#define CTL_OTGSTAT2        BIT(31) /* live VBUS from STAT2 pad when OTGSTAT_CTRL = 0 */
#define CTL_REG_OTGSTAT     (3u << 28)
#define CTL_OTGSTAT_CTRL    BIT(27) /* 0 = VBUS/ID from STAT pads */
#define CTL_IDDIG_SW        BIT(26) /* a device, not a host */
#define CTL_PHY_ISO         BIT(24)
#define CTL_WAKEUP_INT_MODE BIT(23)
#define CTL_USB_ON          (7u << 15)
/* Its interrupt off: left on, it keeps the chip's master clock from
 * gating. */
#define CTL_BVALID_CLR     BIT(14)
#define CTL_CLK_RESETS     (3u << 10) /* the PHY's and the bus clock's, low is reset */
#define CTL_PHY_RESETB     BIT(6)
#define CTL_SOFT_LDO_PWRDN BIT(5)    /* the PHY's supplies by the two bits below */
#define CTL_LDOS           (3u << 2) /* digital and analogue, set is on */
#define CTL_WAKEUP_INT_INV BIT(1)

#define PHY_CFG      (HSOTGCTRL_BASE + 0x04)
#define PHY_CFG_IDDQ BIT(1) /* pads and PLL off */

#define P1CTL              (HSOTGCTRL_BASE + 0x08)
#define P1_CLOCK_REQ_CLEAR BIT(31)
/* Set, it keeps the chip out of its low power state. */
#define P1_CLOCK_REQUEST BIT(30)
#define P1_OEB_IS_TXEB   BIT(15)
#define P1_PHY_MODE      (3u << 2)
#define P1_PHY_MODE_OTG  (2u << 2)
#define P1_SOFT_RESET    BIT(1) /* low is reset */
#define P1_NON_DRIVING   BIT(0) /* off the data lines, pull-up included */

#define BC_STATUS         (HSOTGCTRL_BASE + 0x0c)
#define BC_STATUS_SDP     BIT(0)
#define BC_CFG            (HSOTGCTRL_BASE + 0x10)
#define BC_CFG_KEY        0x55560000u
#define BC_CFG_SW_OVWR_EN BIT(16)
#define BC_CFG_KEPT       0xfffcu

#define PHY_CTRL              (HSOTGCTRL_BASE + 0x1c)
#define PHY_CTRL_SUSPEND_MASK BIT(11)

#define KPM_POLICY_MASK(n)  (0x010 + 4 * (n))
#define KPM_POLICY_USB_OTG  BIT(11)
#define KPM_USB_OTG_CLKGATE 0x348
#define KPM_AHB_SOFTRST     0x008
#define KPM_RST_USB_OTG     BIT(2)
#define KHUB_POLICY_MASK1   0x010
#define KHUB_POLICY_MDIO    BIT(22)
#define KHUB_MDIO_CLKGATE   0x30c
#define CLKGATE_EN          BIT(0)
#define CLKGATE_SW          BIT(1)
#define CLKGATE_STPRSTS     BIT(16)

#define MDIO_CTRL        (CHIPREG_BASE + 0x3c)
#define MDIO_WRITE_START BIT(31)
#define MDIO_USB_PHY     (BIT(29) | 9u << 24)
#define MDIO_REG(n, v)   (MDIO_USB_PHY | MDIO_WRITE_START | (uint32_t)(n) << 16 | (v))

/* VBUS from the PMU, pulled down. */
#define PAD_STAT1 0x1f0
#define PAD_STAT2 0x1f4
#define PAD_STAT  0x43

struct phy_step {
	uint32_t reg, clr, set;
	uint8_t wait_ms;
};

/* The first three are the vendor's driver at its start, so that nothing
 * hangs on what ran before; the rest is the bootloader, with its waits. */
static const struct phy_step phy_up[] = {
	{ P1CTL, P1_OEB_IS_TXEB, 0, 2 },
	{ P1CTL, P1_SOFT_RESET, 0, 2 },
	{ P1CTL, P1_PHY_MODE, P1_PHY_MODE_OTG | P1_SOFT_RESET, 2 },
	{ OTGCTL, 0, CTL_SOFT_LDO_PWRDN, 2 },
	{ OTGCTL, CTL_PHY_RESETB, 0, 2 },
	{ OTGCTL, CTL_CLK_RESETS, 0, 2 },
	{ OTGCTL, 0, CTL_CLK_RESETS, 2 },
	{ OTGCTL, 0, CTL_LDOS, 2 },
	{ PHY_CFG, PHY_CFG_IDDQ, 0, 0 },
	{ PHY_CTRL, 0, PHY_CTRL_SUSPEND_MASK, 0 },
	{ OTGCTL, CTL_PHY_ISO, 0, 2 },
	{ P1CTL, 0, P1_CLOCK_REQUEST, 0 },
	{ P1CTL, 0, P1_CLOCK_REQ_CLEAR, 2 },
	{ OTGCTL, 0, CTL_PHY_RESETB, 2 },
};

/* The vendor's driver when the cable goes. */
static const struct phy_step phy_down[] = {
	{ OTGCTL, CTL_WAKEUP_INT_MODE | CTL_WAKEUP_INT_INV, CTL_BVALID_CLR, 0 },
	{ P1CTL, 0, P1_NON_DRIVING, 0 },
	{ PHY_CFG, 0, PHY_CFG_IDDQ, 0 },
	{ OTGCTL, 0, CTL_SOFT_LDO_PWRDN, 0 },
	{ OTGCTL, 0, CTL_PHY_ISO, 0 },
	{ OTGCTL, CTL_LDOS, 0, 0 },
	{ P1CTL, P1_CLOCK_REQUEST, 0, 0 },
	{ P1CTL, P1_CLOCK_REQ_CLEAR, 0, 0 },
	{ OTGCTL, CTL_REG_OTGSTAT, 0, 0 },
};

/* The block's clock is off, so none of its registers may be touched. */
static bool resting = true;

static void rmw(uint32_t reg, uint32_t clr, uint32_t set)
{
	writel((readl(reg) & ~clr) | set, reg);
}

static void phy_steps(const struct phy_step *s, unsigned n)
{
	for (; n; n--, s++) {
		rmw(s->reg, s->clr, s->set);
		if (s->wait_ms)
			delay_ms(s->wait_ms);
	}
}

/* The clock of the controller and the glue block, allowed in every
 * policy as the bootloader has it. Only the gate says whether it runs. */
static bool otg_clock(bool on)
{
	ccu_unlock(KPM_CCU_BASE);
	if (on && !ccu_policy_mask(KPM_CCU_BASE, KPM_POLICY_MASK(0), KPM_POLICY_USB_OTG, true))
		log_printf("usb: otg clock not taken into policy\n");
	uint32_t gate = KPM_CCU_BASE + KPM_USB_OTG_CLKGATE;
	writel(readl(gate) | CLKGATE_SW, gate);
	bool ok = ccu_gate(KPM_CCU_BASE, KPM_USB_OTG_CLKGATE, CLKGATE_EN, CLKGATE_STPRSTS, on);
	ccu_lock(KPM_CCU_BASE);
	return ok;
}

/* The PHY's current and supply references, over a bus that is clocked
 * for these writes only. */
static void phy_tune(void)
{
	ccu_unlock(KHUB_CCU_BASE);
	if (!ccu_policy_mask(KHUB_CCU_BASE, KHUB_POLICY_MASK1, KHUB_POLICY_MDIO, true))
		log_printf("usb: mdio clock not taken into policy\n");
	uint32_t gate = KHUB_CCU_BASE + KHUB_MDIO_CLKGATE;
	writel(readl(gate) | CLKGATE_SW, gate);
	if (ccu_gate(KHUB_CCU_BASE, KHUB_MDIO_CLKGATE, CLKGATE_EN, CLKGATE_STPRSTS, true)) {
		writel(MDIO_USB_PHY, MDIO_CTRL);
		writel(MDIO_REG(0, 0x18), MDIO_CTRL);
		delay_ms(1);
		writel(MDIO_REG(1, 0x80), MDIO_CTRL);
		writel(MDIO_USB_PHY, MDIO_CTRL);
		delay_ms(1);
	} else {
		log_printf("usb: mdio clock did not start, phy left untuned\n");
	}
	ccu_gate(KHUB_CCU_BASE, KHUB_MDIO_CLKGATE, CLKGATE_EN, CLKGATE_STPRSTS, false);
	ccu_lock(KHUB_CCU_BASE);
}

/* The stack's own reset waits without an end, and the reset only
 * finishes with the PHY's clock running into the controller, which the
 * stack stops as it stops. */
static bool core_reset(void)
{
	writel(0, DWC2_PCGCCTL);
	writel(GRSTCTL_CSFTRST, DWC2_GRSTCTL);
	uint32_t t0 = time_us();
	for (;;) {
		uint32_t v = readl(DWC2_GRSTCTL);
		if (!(v & GRSTCTL_CSFTRST) && (v & GRSTCTL_AHBIDLE))
			return true;
		if (time_us() - t0 > CORE_RESET_US)
			return false;
	}
}

const char *usb_port_restore(void)
{
	bcmpmu_otg_rest(false);
	if (!otg_clock(true)) {
		otg_clock(false);
		resting = true;
		return "otg clock";
	}
	resting = false;
	if (!regulator_enable(PMU_REG_USB, 0))
		delay_ms(2);
	rmw(P1CTL, 0, P1_NON_DRIVING);
	phy_steps(phy_up, ARRAY_SIZE(phy_up));
	pad_write(PAD_STAT2, PAD_STAT);
	pad_write(PAD_STAT1, PAD_STAT);
	phy_tune();
	rmw(OTGCTL, CTL_OTGSTAT_CTRL | CTL_REG_OTGSTAT, CTL_IDDIG_SW | CTL_USB_ON | CTL_BVALID_CLR);
	wdt_feed();
	delay_ms(200);
	/* If the STAT2 pad is not reporting VBUS high while the PMU sees a cable,
	 * drive B-valid through HSOTGCTRL like the vendor Linux driver does. */
	if (!(readl(OTGCTL) & CTL_OTGSTAT2) && vbus_is_present())
		rmw(OTGCTL, 0, CTL_OTGSTAT_CTRL | CTL_REG_OTGSTAT);
	if (core_reset())
		return NULL;
	rst_pulse(KPM_RST_BASE, KPM_AHB_SOFTRST, KPM_RST_USB_OTG, 10);
	return core_reset() ? NULL : "controller reset";
}

/* The bootloader's fastboot is still attached, with the controller's
 * DMA armed on the bootloader's buffers: the host has to see it go and
 * the controller has to forget, before anything else. Without fastboot
 * the PHY may be off and that reset not finish; the one after the PHY
 * came up counts. */
bool usb_port_init(void)
{
	bool forgot = false;
	if (otg_clock(true)) {
		rmw(P1CTL, 0, P1_NON_DRIVING);
		if (!(readl(PHY_CFG) & PHY_CFG_IDDQ)) {
			writel(0, DWC2_PCGCCTL);
			rmw(DWC2_GAHBCFG, GAHBCFG_GINT, 0);
			rmw(DWC2_DCTL, 0, DCTL_SDIS);
			forgot = core_reset();
			if (!forgot) {
				rst_pulse(KPM_RST_BASE, KPM_AHB_SOFTRST, KPM_RST_USB_OTG, 10);
				forgot = core_reset();
			}
		}
	}
	const char *fail = usb_port_restore();
	if (resting) {
		log_printf("usb: %s did not start\n", fail);
		return false;
	}
	log_printf("usb: core %08lx, hwcfg %08lx %08lx %08lx %08lx%s%s%s\n", readl(DWC2_GSNPSID),
		   readl(DWC2_GHWCFG(1)), readl(DWC2_GHWCFG(2)), readl(DWC2_GHWCFG(3)),
		   readl(DWC2_GHWCFG(4)), forgot ? "" : ", first reset timed out", fail ? ", " : "",
		   fail ? fail : "");
	log_printf("usb: otgctl %08lx, phy %08lx %08lx, bc %08lx\n", readl(OTGCTL), readl(PHY_CFG),
		   readl(P1CTL), readl(BC_STATUS));
	return !fail;
}

/* The PHY's charger detection holds the data lines: on a standard port
 * the bootloader takes them from it, and gives any other port time
 * instead. */
static void bc_release(void)
{
	if (!(readl(BC_STATUS) & BC_STATUS_SDP)) {
		delay_ms(120);
		return;
	}
	delay_ms(60);
	writel((readl(BC_CFG) & BC_CFG_KEPT) | BC_CFG_KEY | BC_CFG_SW_OVWR_EN, BC_CFG);
	delay_us(160);
}

/* The bootloader's way of attaching, the pull-up included: the PHY onto
 * the lines, the pull-up, then 10 ms of PHY reset. The stack's connect
 * after it finds the pull-up on. The interrupt stays out meanwhile, as
 * its handler waits on a controller that has no PHY clock in that
 * reset. */
const char *usb_port_attach(void)
{
	irq_mask(USB_IRQ);
	if (!vbus_is_present() && !(readl(OTGCTL) & CTL_OTGSTAT2))
		return "no vbus";
	bc_release();
	rmw(P1CTL, P1_NON_DRIVING, 0);
	delay_us(100);
	rmw(DWC2_DCTL, DCTL_SDIS, 0);
	rmw(P1CTL, P1_SOFT_RESET, 0);
	delay_ms(10);
	rmw(P1CTL, 0, P1_SOFT_RESET);
	irq_unmask(USB_IRQ);
	return NULL;
}

bool usb_port_rest(void)
{
	if (resting)
		return true;
	irq_mask(USB_IRQ);
	/* dwc2_core_deinit() gates HCLK/PCLK in PCGCCTL; core regs stall AHB while gated. */
	if (!(readl(DWC2_PCGCCTL) & 3u)) {
		rmw(DWC2_GAHBCFG, GAHBCFG_GINT, 0);
		rmw(DWC2_DCTL, 0, DCTL_SDIS);
	}
	phy_steps(phy_down, ARRAY_SIZE(phy_down));
	if ((readl(P1CTL) & P1_CLOCK_REQUEST) || !(readl(PHY_CFG) & PHY_CFG_IDDQ))
		return false;
	if (!otg_clock(false))
		return false;
	regulator_disable(PMU_REG_USB);
	resting = true;
	bcmpmu_otg_rest(true);
	return true;
}

bool usb_port_is_resting(void)
{
	return resting;
}

const char *usb_port_get_rest_note(void)
{
	return "";
}

bool usb_port_is_connected(void)
{
	bool vbus = vbus_is_present() || (!resting && (readl(OTGCTL) & CTL_OTGSTAT2));
	return vbus && tud_connected() && !tud_suspended();
}
