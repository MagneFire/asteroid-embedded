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
#define PCGCCTL_GATED   3u
#define CORE_RESET_US   10000

#define UPHYPWR           (UPHY_BASE + 0x00)
#define UPHYPWR_PHY0_DOWN 0x39u /* sleep, OTG off, analogue off, suspend */
#define UPHYCLK           (UPHY_BASE + 0x04)
#define UPHYCLK_24MHZ     (2u << 8 | 5u)
#define URSTCON           (UPHY_BASE + 0x08)
#define URSTCON_OTG_ALL   7u /* the PHY, the controller's AHB and PHY links */
#define UPHYTUNE          (UPHY_BASE + 0x24)
/* Squelch -15 %, HS DC level +12 %. */
#define TUNE_MASK (7u << 11 | 0xfu)
#define TUNE_SET  (6u << 11 | 0x9u)

static bool resting = true;

static void rmw(uint32_t reg, uint32_t clr, uint32_t set)
{
	writel((readl(reg) & ~clr) | set, reg);
}

static bool clocked(void)
{
	return readl(CMU_GATE_IP_FSYS) & GATE_USBOTG;
}

void usb_port_detach(void)
{
	if (clocked() && !(readl(DWC2_PCGCCTL) & PCGCCTL_GATED))
		rmw(DWC2_DCTL, 0, DCTL_SDIS);
}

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

/* The core reset neither ends a transfer nor clears the DMA setting; link resets do the first. */
const char *usb_port_restore(void)
{
	rmw(CMU_GATE_IP_FSYS, 0, GATE_USBOTG);
	resting = false;
	writel(UPHYCLK_24MHZ, UPHYCLK);
	rmw(PMU_USBPHY_CONTROL, 0, USBPHY_ENABLE);
	rmw(UPHYPWR, UPHYPWR_PHY0_DOWN, 0);
	rmw(URSTCON, 0, URSTCON_OTG_ALL);
	delay_us(10);
	rmw(URSTCON, URSTCON_OTG_ALL, 0);
	delay_us(80);
	rmw(UPHYTUNE, TUNE_MASK, TUNE_SET);
	if (!core_reset())
		return "controller reset";
	writel(0, DWC2_GAHBCFG);
	return NULL;
}

/* Interrupt off first, as fastboot still has its DMA armed. */
bool usb_port_init(void)
{
	uint32_t gate = readl(CMU_GATE_IP_FSYS);
	if ((gate & GATE_USBOTG) && !(readl(DWC2_PCGCCTL) & PCGCCTL_GATED))
		rmw(DWC2_GAHBCFG, GAHBCFG_GINT, 0);
	rmw(CMU_GATE_IP_FSYS, 0, GATE_USBOTG);
	const char *fail = usb_port_restore();
	log_printf("usb: core %08lx, hwcfg %08lx %08lx %08lx %08lx%s%s\n", readl(DWC2_GSNPSID),
		   readl(DWC2_GHWCFG(1)), readl(DWC2_GHWCFG(2)), readl(DWC2_GHWCFG(3)),
		   readl(DWC2_GHWCFG(4)), fail ? ", " : "", fail ? fail : "");
	return !fail;
}

const char *usb_port_attach(void)
{
	return NULL;
}

bool usb_port_rest(void)
{
	if (resting)
		return true;
	irq_mask(USB_IRQ);
	if (!(readl(DWC2_PCGCCTL) & PCGCCTL_GATED)) {
		rmw(DWC2_GAHBCFG, GAHBCFG_GINT, 0);
		rmw(DWC2_DCTL, 0, DCTL_SDIS);
	}
	rmw(UPHYPWR, 0, UPHYPWR_PHY0_DOWN);
	rmw(PMU_USBPHY_CONTROL, USBPHY_ENABLE, 0);
	rmw(CMU_GATE_IP_FSYS, GATE_USBOTG, 0);
	resting = true;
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
	return !resting && tud_connected() && !tud_suspended();
}
