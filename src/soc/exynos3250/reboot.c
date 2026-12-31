/* With a charger in, S-Boot starts its charging mode unless INFORM2 has its magic. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/mmu.h"
#include "sensors/hub.h"
#include "sensors/steps.h"
#include "events.h"
#include "log.h"
#include "settings.h"

#define GICD_CTLR GICD_BASE

static bool power_off;
static uint32_t last_rst_stat;

void reboot_init(void)
{
	last_rst_stat = readl(PMU_RST_STAT);
	writel(SBOOT_REBOOT_MAGIC, PMU_INFORM(2));
	writel(SBOOT_MODE_NORMAL, PMU_INFORM(3));
}

void reboot_last_reset(char *buf, size_t n)
{
	reset_reason_format(buf, n, last_rst_stat);
}

void reboot_reason_fastboot(void)
{
	writel(SBOOT_MODE_FOTA, PMU_INFORM(3));
}

void power_off_arm(void)
{
	power_off = true;
}

/* Powered by USB, the PMIC ignores a low PS_HOLD, so a reset follows. */
static void __attribute__((noreturn)) reset_now(void)
{
	irq_disable();
	if (!reboot_for_fault)
		usb_port_detach();
	/* S-Boot runs at its own speed, on whatever the supply is at. */
	cpu_clock_boot_supply();
	dcache_clean_invalidate_all();
	bool fastboot = reboot_target == REBOOT_BOOTLOADER || reboot_target == REBOOT_RECOVERY ||
			(reboot_for_fault && board->crash_to_fastboot);
	writel(power_off ? 0 : SBOOT_REBOOT_MAGIC, PMU_INFORM(2));
	writel(fastboot && !power_off ? SBOOT_MODE_FOTA : SBOOT_MODE_NORMAL, PMU_INFORM(3));
	if (power_off) {
		writel(readl(PMU_PS_HOLD_CONTROL) & ~PS_HOLD_HIGH, PMU_PS_HOLD_CONTROL);
		delay_ms(1000);
	}
	writel(0, GICD_CTLR);
	writel(1, PMU_SWRESET);
	for (;;)
		;
}

void reboot(void)
{
	settings_flush();
	events_flush();
	if (!reboot_for_fault) {
		hub_power_off();
		steps_poll();
		steps_save();
	}
	boot_stage(BOOT_STAGE("end "));
	reset_now();
}

/* At once, as more could hang on the same bus. */
void reboot_fatal(const char *what)
{
	uint32_t lr = (uint32_t)(uintptr_t)__builtin_return_address(0);
	fault_record(what, lr, lr, (uint32_t)(uintptr_t)__builtin_frame_address(0), NULL);
	reboot_for_fault = true;
	reset_now();
}

int soc_dload_mode(bool on)
{
	return -ENODEV;
}

int soc_ram_boot(const uint8_t *kernel)
{
	return -ENODEV;
}
