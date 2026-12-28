#define CFG_TUD_DWC2_SLAVE_ENABLE 1
#define CFG_TUD_DWC2_DMA_ENABLE   0
/* The PHY hands VBUS to the core; the B-valid override bits may be reserved here. */
#define CFG_TUD_CONFIGURE_DWC2_DEFAULT { .bm_double_buffered = 0, .vbus_sensing = true }
#include "asteroid.h"
#include "usb/usb.h"
#include "tusb_option.h"

#undef CFG_TUD_MEM_DCACHE_ENABLE
#define CFG_TUD_MEM_DCACHE_ENABLE 0

#define TUP_USBIP_DWC2_AT32
#define DWC2_AT32_H_

#include "common/tusb_common.h"
#include "portable/synopsys/dwc2/dwc2_type.h"

#define DWC2_EP_MAX     16
#define DFIFO_WORDS_MIN 1024

static dwc2_controller_t _dwc2_controller[] = {
	{ .reg_base = DWC2_BASE,
	  .irqnum = USB_IRQ,
	  .ep_count = 8,
	  .otg_dfifo_depth = DFIFO_WORDS_MIN },
};

static inline void dwc2_clock_init(uint8_t rhport, tusb_role_t role)
{
	const dwc2_regs_t *dwc2 = (const dwc2_regs_t *)_dwc2_controller[0].reg_base;
	const dwc2_ghwcfg2_t cfg2 = { .value = dwc2->ghwcfg2 };
	const dwc2_ghwcfg3_t cfg3 = { .value = dwc2->ghwcfg3 };
	const dwc2_ghwcfg4_t cfg4 = { .value = dwc2->ghwcfg4 };

	if (!cfg3.dfifo_depth)
		return;
	_dwc2_controller[0].ep_count = (uint8_t)(cfg2.num_dev_ep + 1);
	_dwc2_controller[0].ep_in_count = (uint8_t)(cfg4.num_dev_in_eps + 1);
	_dwc2_controller[0].otg_dfifo_depth = (uint16_t)cfg3.dfifo_depth;
}

static inline void dwc2_int_set(uint8_t rhport, tusb_role_t role, bool enabled)
{
	if (enabled)
		irq_unmask(_dwc2_controller[rhport].irqnum);
	else
		irq_mask(_dwc2_controller[rhport].irqnum);
}

#define dwc2_dcd_int_enable(_rhport)  dwc2_int_set(_rhport, TUSB_ROLE_DEVICE, true)
#define dwc2_dcd_int_disable(_rhport) dwc2_int_set(_rhport, TUSB_ROLE_DEVICE, false)

static inline void dwc2_remote_wakeup_delay(void)
{
	delay_ms(2);
}

/* The stack's 16-bit interface with a turnaround of 5 suits this PHY. */
static inline void dwc2_phy_init(dwc2_regs_t *dwc2, uint8_t hs_phy_type)
{
}

static inline void dwc2_phy_update(dwc2_regs_t *dwc2, uint8_t hs_phy_type)
{
}

static inline void dwc2_phy_deinit(dwc2_regs_t *dwc2, uint8_t hs_phy_type)
{
}

#include "portable/synopsys/dwc2/dwc2_common.c"
#include "portable/synopsys/dwc2/dcd_dwc2.c"

bool dcd_is_stuck(void)
{
	return false;
}
