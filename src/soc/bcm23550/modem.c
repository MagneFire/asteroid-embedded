/* The modem at start-up. u-boot loads the CP's images and starts its R4
 * in cp_boot, which spins until the init address is written. By default
 * the R4 is let run the way the vendor kernel's cpStart does it, then
 * asked for airplane mode; parked with the island off instead if the
 * key store says so, or after repeated CP crashes.
 *
 * Once the island is off, any access to modem space stalls the bus for
 * good, so nothing there is touched unless the island is known to be on. */
#include <string.h>
#include "asteroid.h"
#include "console/console.h"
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

#define ROOT_PD_SOFT_RSTN 0x08u
#define MDM_SOFT_RSTN     BIT(6)
#define BMDM_RST_BASE     0x3a055f00u
#define BMDM_CP_RSTN      (BMDM_RST_BASE + 0x18u)
#define CP_RSTN_HOLD      2u
#define CP_RSTN_RUN       3u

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

#define KEY_MODEM    "modem.boot"
#define KEY_CRASHES  "modem.crashes"
#define CRASHES_PARK 3u

enum {
	BOOT_PARK,
	BOOT_CP_NORF,
	BOOT_MODES
};

static const char *const boot_names[BOOT_MODES] = { "park", "cp norf" };
static const char *const state_names[] = { "off", "left on", "parked", "running" };

static enum modem_state state;
static uint8_t booted;
static uint32_t crashes;
static bool crash_parked;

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

/* The loop at the R4's reset vector, read back. */
static bool reset_vector_loop(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(wfi_loop); i++)
		writel(wfi_loop[i], CP_ITCM + 4 * i);
	dsb();
	for (unsigned i = 0; i < ARRAY_SIZE(wfi_loop); i++)
		if (readl(CP_ITCM + 4 * i) != wfi_loop[i])
			return false;
	return true;
}

static bool island_up(void)
{
	for (unsigned i = 0; i < 1000; i++) {
		if (MODEM_VI(readl(PWRMGR_PI_VOLTAGE_ACTUAL)))
			return true;
		delay_us(10);
	}
	return false;
}

/* The modem domain and the R4 reset as the vendor's ResetCP does, with
 * the loop at the R4's reset vector in between, and the R4 started if
 * the reset stopped it. The modem override holds the island on until
 * cpu_idle_modem_parked. */
static const char *reset_into_loop(void)
{
	uint32_t pi = readl(PWRMGR_PI_DEFAULT_STATE);
	if (!(pi & PI_OVR_MODEM)) {
		writel(pi | PI_OVR_MODEM, PWRMGR_PI_DEFAULT_STATE);
		dsb();
	}
	if (!island_up())
		return "island off, modem not touched";
	uint32_t flags = irq_save();
	rst_pulse(ROOT_RST_BASE, ROOT_PD_SOFT_RSTN, MDM_SOFT_RSTN, 1);
	bool loop = reset_vector_loop();
	writel(CCU_WR_ACCESS_KEY, BMDM_RST_BASE);
	delay_us(1);
	writel(CP_RSTN_HOLD, BMDM_CP_RSTN);
	delay_us(1);
	uint32_t r4 = 0;
	if (loop) {
		writel(CP_RSTN_RUN, BMDM_CP_RSTN);
		delay_us(1);
		r4 = readl(BMODEM_R4_CFG0);
		if ((r4 & R4_STARTED) != R4_STARTED)
			writel(R4_STARTED, BMODEM_R4_CFG0);
		delay_us(10);
	}
	sleep_island();
	irq_restore(flags);
	if (!loop)
		return "reset vector not written, r4 held in reset";
	return r4 == R4_STARTED ? "r4 left started" : "r4 started again";
}

static void count_crash(void)
{
	uint8_t n = 0;
	kv_get(KEY_CRASHES, &n, 1);
	if (n < UINT8_MAX)
		n++;
	if (kv_set(KEY_CRASHES, &n, 1))
		log_printf("modem: crash count not kept\n");
	uint8_t mode = BOOT_PARK;
	if (n >= CRASHES_PARK && boot_setting() != BOOT_PARK && !kv_set(KEY_MODEM, &mode, 1))
		log_printf("modem: %u CP crashes, park from the next boot\n", n);
}

void modem_crash_park(void)
{
	if (state != MODEM_RUNNING)
		return;
	ipc_stop();
	sched_cancel(&norf_task);
	const char *how = reset_into_loop();
	cpu_idle_modem_parked();
	state = MODEM_PARKED;
	crash_parked = true;
	log_printf("modem: crashed CP parked, %s, pi state %08lx, event 109 %08lx\n", how,
		   readl(PWRMGR_PI_DEFAULT_STATE), readl(PWRMGR_EVENT(EV_MODEM_VREQ)));
	crashes++;
	count_crash();
}

static bool norf_run(uint32_t now)
{
	log_printf("modem: no-RF requests %s\n", cprpc_send_norf() ? "sent" : "not sent");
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

bool modem_island_is_on(void)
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
 * does. modem cplog on|off shows or hides the CP's own log, modem crash
 * [addr] the CP's crash summary; with no argument, what this boot did. */
void modem_command(const char *args, say_fn say)
{
	for (uint8_t i = 0; i < BOOT_MODES; i++)
		if (!strcmp(args, boot_names[i])) {
			kv_del(KEY_CRASHES);
			if (kv_set(KEY_MODEM, &i, 1))
				say("not kept\n");
			else
				say("modem %s from the next boot\n", boot_names[i]);
			return;
		}
	if (!strcmp(args, "cplog on") || !strcmp(args, "cplog off")) {
		cplog_set_enabled(args[7] == 'n');
		say("cp log %s\n", args + 6);
		return;
	}
	if (console_parse_word(&args, "crash")) {
		char *end;
		uint32_t dump_addr = (uint32_t)strtoul(args, &end, 16);
		if (*end)
			say("usage: modem crash [hex address]\n");
		else
			ipc_crash_print(dump_addr, say);
		return;
	}
	if (*args && strcmp(args, "status")) {
		say("usage: modem [park | cp norf | cplog on|off | crash [addr] | status]\n");
		return;
	}
	say("modem %s, booted to %s, next boot %s, voltage %08lx, mmsr %02x, pi state %08lx\n",
	    state_names[state], boot_names[booted], boot_names[boot_setting()],
	    readl(PWRMGR_PI_VOLTAGE_ACTUAL), pmic_read(PMU_MMSR), readl(PWRMGR_PI_DEFAULT_STATE));
	uint8_t kept = 0;
	kv_get(KEY_CRASHES, &kept, 1);
	say("cp crashes %lu this boot, %u of %u since the last modem park|cp norf%s%s\n", crashes,
	    kept, CRASHES_PARK, kept >= CRASHES_PARK ? ", boot setting set to park" : "",
	    crash_parked ? ", parked after a crash" : "");
	if (state != MODEM_RUNNING)
		return;
	ipc_status(say);
	cprpc_status(say);
	if (modem_island_is_on())
		say("bmdm policy %08lx activity %08lx pll %08lx cp gate %08lx, dsp policy %08lx\n",
		    readl(BMDM_POLICY_DBG), readl(BMDM_ACTIVITY_MON1), readl(BMDM_PLLMDM_CTRL),
		    readl(BMDM_CP_CLKGATE), readl(DSP_POLICY_DBG));
	else
		say("island off, modem space not read\n");
}
