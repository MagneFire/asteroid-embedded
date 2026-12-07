/* The modem at start-up. u-boot loads the CP's images and starts its R4
 * in cp_boot, which spins until the init address is written. Nothing
 * here uses the modem, so the R4 is parked with the island off.
 *
 * Once the island is off, any access to modem space stalls the bus for
 * good, so nothing there is touched unless the island is known to be on. */
#include "asteroid.h"

#define MODEM_VI(v) ((v) >> 12 & 0xfu)

#define BMODEM_R4_CFG0 0x3a004000u
#define R4_STARTED     5u
#define CP_DTCM        0x3ad00000u
#define CP_DTCM_R4     0x20000u
#define CP_INIT_ADDR   (CP_DTCM + 0x434u)
#define CP_BOOT_SPIN   0x20400u

#define BMDM_PWRMGR           0x3a057000u
#define BMDM_SW0_EVENT        (BMDM_PWRMGR + 0x1cu)
#define BMDM_SW0_POLICY       (BMDM_PWRMGR + 0x21cu)
#define BMDM_HUB_WAKEUP_EVENT (BMDM_PWRMGR + 0x34u)
#define BMDM_EXT_WAKEUP_EVENT (BMDM_PWRMGR + 0x38u)
#define BMDM_EV_ACTIVE        BIT(0)

static const uint32_t wfi_loop[] = {
	0xf10c00c0, /* cpsid if */
	0xf57ff04f, /* dsb sy */
	0xe320f003, /* wfi */
	0xeafffffc, /* b dsb */
};

/* The CP's own sleep: SW0 active at policy OFF, then the wakeups
 * cleared, EXT_WAKEUP last as the island goes off with it. */
static void sleep_island(void)
{
	writel(0, BMDM_SW0_POLICY);
	writel(BMDM_EV_ACTIVE, BMDM_SW0_EVENT);
	writel(0, BMDM_HUB_WAKEUP_EVENT);
	writel(0, BMDM_EXT_WAKEUP_EVENT);
	dsb();
}

static enum modem_state park(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(wfi_loop); i++)
		writel(wfi_loop[i], CP_DTCM + 4 * i);
	dsb();
	writel(CP_DTCM_R4, CP_INIT_ADDR);
	delay_us(10);
	sleep_island();
	return MODEM_PARKED;
}

enum modem_state modem_boot(void)
{
	if (!MODEM_VI(readl(PWRMGR_PI_VOLTAGE_ACTUAL))) {
		log_printf("modem: island already off\n");
		return MODEM_OFF;
	}
	uint32_t r4 = readl(BMODEM_R4_CFG0), init = readl(CP_INIT_ADDR);
	if (r4 != R4_STARTED || init != CP_BOOT_SPIN) {
		log_printf("modem: left on, r4 %lx init %lx\n", r4, init);
		return MODEM_LEFT;
	}
	return park();
}
