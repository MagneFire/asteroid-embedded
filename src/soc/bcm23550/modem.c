/* The modem at start-up. u-boot loads the CP's images and starts its R4
 * in cp_boot, which spins until the init address is written. By default
 * the R4 is let run the way the vendor kernel's cpStart does it, then
 * asked for airplane mode; parked with the island off instead if the
 * key store says so.
 *
 * Once the island is off, any access to modem space stalls the bus for
 * good, so nothing there is touched unless the island is known to be on. */
#include <string.h>
#include "asteroid.h"
#include "sched.h"
#include "storage/storage.h"

#define MODEM_VI(v) ((v) >> 12 & 0xfu)
#define PMU_MMSR    0xc9u

#define BMODEM_R4_CFG0 0x3a004000u
#define R4_STARTED     5u
#define CP_ITCM        0x3ac00000u
#define CP_RESET_JUMP  0xea0080feu
#define CP_DTCM        0x3ad00000u
#define CP_DTCM_R4     0x20000u
#define CP_MAIN_ADDR   (CP_DTCM + 0x430u)
#define CP_INIT_ADDR   (CP_DTCM + 0x434u)
#define CP_BOOT_SPIN   0x20400u
#define CP_BOOT_MAIN   0x20438u

#define BMDM_PWRMGR           0x3a057000u
#define BMDM_SW0_EVENT        (BMDM_PWRMGR + 0x1cu)
#define BMDM_SW0_POLICY       (BMDM_PWRMGR + 0x21cu)
#define BMDM_HUB_WAKEUP_EVENT (BMDM_PWRMGR + 0x34u)
#define BMDM_EXT_WAKEUP_EVENT (BMDM_PWRMGR + 0x38u)
#define BMDM_EV_ACTIVE        BIT(0)

#define BMDM_CP_CLKGATE    (BMDM_CCU_BASE + 0x200u)
#define BMDM_PLLMDM_CTRL   (BMDM_CCU_BASE + 0xc00u)
#define BMDM_ACTIVITY_MON1 (BMDM_CCU_BASE + 0xe40u)
#define BMDM_POLICY_DBG    (BMDM_CCU_BASE + 0xec0u)
#define DSP_POLICY_DBG     (DSP_CCU_BASE + 0xec0u)

#define NORF_DELAY_MS 24000u

#define KEY_MODEM "modem.boot"

enum {
	BOOT_PARK,
	BOOT_CP_NORF,
	BOOT_MODES
};

static const char *const boot_names[BOOT_MODES] = { "park", "cp norf" };
static const char *const state_names[] = { "off", "left on", "parked", "running" };

static enum modem_state state;
static uint8_t booted;

static bool norf_run(uint32_t now);
static struct sched_task norf_task = { .name = "modem norf", .run = norf_run };

static const uint32_t wfi_loop[] = {
	0xf10c00c0, /* cpsid if */
	0xf57ff04f, /* dsb sy */
	0xe320f003, /* wfi */
	0xeafffffc, /* b dsb */
};

static bool boot_saved(uint8_t *mode)
{
	return kv_get(KEY_MODEM, mode, 1) == 1 && *mode < BOOT_MODES;
}

static uint8_t boot_setting(void)
{
	uint8_t mode;
	return boot_saved(&mode) ? mode : BOOT_CP_NORF;
}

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

static bool norf_run(uint32_t now)
{
	log_printf("modem: no-RF requests %s\n", cprpc_norf() ? "sent" : "not sent");
	return false;
}

static void capi2_rx(uint32_t ep, const volatile uint8_t *data, uint32_t len)
{
	if (ep == EP_CP_LOG)
		cplog_rx(data, len);
	else if (ep == EP_CAPI2_AP)
		cprpc_rx(data, len);
}

static enum modem_state start(void)
{
	ccu_freq_volt(BMDM_CCU_BASE);
	ccu_freq_volt(DSP_CCU_BASE);
	memset((void *)IPC_BASE, 0, IPC_SIZE);
	dsb();
	writel(readl(CP_MAIN_ADDR), CP_INIT_ADDR);
	dsb();
	log_printf("modem: started at %lx\n", readl(CP_INIT_ADDR));
	ipc_set_receiver(capi2_rx);
	ipc_start();
	if (booted == BOOT_CP_NORF && sched_add(&norf_task))
		sched_after(&norf_task, time_ms(), NORF_DELAY_MS);
	return MODEM_RUNNING;
}

bool modem_island_on(void)
{
	return state == MODEM_RUNNING && MODEM_VI(readl(PWRMGR_PI_VOLTAGE_ACTUAL));
}

enum modem_state modem_boot(void)
{
	uint8_t mode;
	bool saved = boot_saved(&mode);
	if (!saved)
		mode = boot_setting();
	log_printf("modem: boot %s, %s\n", boot_names[mode], saved ? "saved" : "default");
	if (!MODEM_VI(readl(PWRMGR_PI_VOLTAGE_ACTUAL))) {
		log_printf("modem: island already off\n");
		return state = MODEM_OFF;
	}
	uint32_t r4 = readl(BMODEM_R4_CFG0), init = readl(CP_INIT_ADDR);
	if (r4 != R4_STARTED || init != CP_BOOT_SPIN) {
		log_printf("modem: left on, r4 %lx init %lx\n", r4, init);
		return state = MODEM_LEFT;
	}
	uint32_t jump = readl(CP_ITCM), main = readl(CP_MAIN_ADDR);
	if (mode != BOOT_PARK && (jump != CP_RESET_JUMP || main != CP_BOOT_MAIN)) {
		log_printf("modem: no fresh preload, reset %08lx main %lx, parking\n", jump, main);
		mode = BOOT_PARK;
	}
	booted = mode;
	return state = mode == BOOT_PARK ? park() : start();
}

/* modem park|cp norf: how the next boot leaves the modem, cp norf
 * asking it for airplane mode after 24 s as the vendor's modem_shutdown
 * does. modem cplog on|off shows or hides the CP's own log; with no
 * argument, what this boot did. */
void modem_command(const char *args, say_fn say)
{
	for (uint8_t i = 0; i < BOOT_MODES; i++)
		if (!strcmp(args, boot_names[i])) {
			if (kv_set(KEY_MODEM, &i, 1))
				say("not kept\n");
			else
				say("modem %s from the next boot\n", boot_names[i]);
			return;
		}
	if (!strcmp(args, "cplog on") || !strcmp(args, "cplog off")) {
		cplog_set(args[7] == 'n');
		say("cp log %s\n", args + 6);
		return;
	}
	if (*args && strcmp(args, "status")) {
		say("usage: modem [park | cp norf | cplog on|off | status]\n");
		return;
	}
	say("modem %s, booted to %s, next boot %s, voltage %08lx, mmsr %02x, pi state %08lx\n",
	    state_names[state], boot_names[booted], boot_names[boot_setting()],
	    readl(PWRMGR_PI_VOLTAGE_ACTUAL), pmic_read(PMU_MMSR), readl(PWRMGR_PI_DEFAULT_STATE));
	if (state != MODEM_RUNNING)
		return;
	ipc_status(say);
	cprpc_status(say);
	if (modem_island_on())
		say("bmdm policy %08lx activity %08lx pll %08lx cp gate %08lx, dsp policy %08lx\n",
		    readl(BMDM_POLICY_DBG), readl(BMDM_ACTIVITY_MON1), readl(BMDM_PLLMDM_CTRL),
		    readl(BMDM_CP_CLKGATE), readl(DSP_POLICY_DBG));
	else
		say("island off, modem space not read\n");
}
