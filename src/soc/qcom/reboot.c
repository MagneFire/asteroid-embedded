/* Reset through PS_HOLD. The IMEM download-mode cookies are cleared
 * first: a stale cookie makes the boot ROM stop in Qualcomm download mode
 * after any reset instead of running the bootloader. The APQ8009W keeps
 * that flag in the secure world only, which scm_wdog_debug_disable
 * clears. If PS_HOLD does not take the chip down, the watchdog bite is
 * the second attempt, after PSCI on the SDA429W. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/mmu.h"
#include "sensors/hub.h"
#include "events.h"
#include "log.h"
#include "settings.h"

void dload_clear(void)
{
	if (!chip->imem_dload) {
		writel(0, IMEM_RESTART_REASON);
		dsb();
		return;
	}
	writel(0, IMEM_DLOAD_MAGIC);
	writel(0, IMEM_DLOAD_MAGIC + 4);
	writel(0, IMEM_EDLOAD_MAGIC);
	writel(0, IMEM_EDLOAD_MAGIC + 4);
	writel(0, IMEM_EDLOAD_MAGIC + 8);
	writel(0, IMEM_RESTART_REASON);
	dsb();
}

/* The restart reason in IMEM tells the bootloader what to do after the
 * reset: stay in fastboot or start the recovery partition. The APQ8009W's
 * bootloader also reads the PMIC's spare PON bits 7:2, so both are written,
 * and the SDA429W's reads only those. */
#define RESTART_FASTBOOT     0x77665500u
#define RESTART_RECOVERY     0x77665502u
#define PON_SOFT_RB_SPARE    0x088f
#define PON_RESTART_FASTBOOT (2u << 2)
#define PON_RESTART_RECOVERY (1u << 2)

static void set_pon_reason(uint8_t pon_reason)
{
	if (chip->pon_restart_reason)
		pmic_write(PON_SOFT_RB_SPARE, (pmic_read(PON_SOFT_RB_SPARE) & 3) | pon_reason);
}

/* The bootloader reads the reason and clears it on every boot, so a hang
 * or watchdog bite from here on stops in fastboot. reset_now clears it
 * again for a deliberate reboot. */
void reboot_reason_fastboot(void)
{
	writel(RESTART_FASTBOOT, IMEM_RESTART_REASON);
	if (chip_is_429())
		set_pon_reason(PON_RESTART_FASTBOOT);
	dsb();
}

static void __attribute__((noreturn)) reset_now(void)
{
	irq_disable();
	if (reboot_for_fault && board->crash_to_fastboot)
		reboot_target = REBOOT_BOOTLOADER;
	dload_clear();
	uint8_t pon_reason = 0;
	if (!pmic_is_power_off_armed())
		pon_reason = (uint8_t)(board->pon_reboot_reason << 2);
	if (reboot_target == REBOOT_BOOTLOADER) {
		writel(RESTART_FASTBOOT, IMEM_RESTART_REASON);
		pon_reason = PON_RESTART_FASTBOOT;
	} else if (reboot_target == REBOOT_RECOVERY) {
		writel(RESTART_RECOVERY, IMEM_RESTART_REASON);
		pon_reason = PON_RESTART_RECOVERY;
	}
	set_pon_reason(pon_reason);
	/* A UI panic or a failed assert only leaves a record. */
	bool crashed = reboot_for_fault || log_has_record();
	if (chip_is_429() && !crashed && !pmic_is_power_off_armed())
		pmic_arm_hard_reset();
	scm_wdog_debug_disable();
	/* Only where the firmware keeps nothing: above its own log on the
	 * APQ8026, between the hole and its log on the APQ8009W, above the
	 * hole on the SDA429W. */
	const struct ramoops_layout *aos = &board->aos_ramoops;
	uint32_t lo = phys_offset ? phys_offset + HOLE_8009_END : RAMOOPS_BASE + RAMOOPS_SIZE;
	uint32_t hi = phys_offset ? RAMOOPS_8009_PHYS : DRAM_END;
	if (chip_is_429()) {
		lo = phys_offset + HOLE_429_END;
		hi = phys_offset + DRAM_END;
	}
	if (aos->size && aos->phys >= lo && aos->phys + aos->size <= hi)
		log_export((volatile uint8_t *)(uintptr_t)(aos->phys - phys_offset), aos);
	dcache_clean_invalidate_all();
	writel(0, MPM2_PS_HOLD);
	delay_ms(1000);
	if (chip_is_429()) {
		if (pmic_is_power_off_armed())
			scm_psci_power_off();
		scm_psci_reset();
	}
	wdt_arm(50, 100, NULL);
	for (;;)
		wfi();
}

void reboot(void)
{
	settings_flush();
	events_flush();
	if (board->fuel_gauge && board->fuel_gauge->power_off)
		board->fuel_gauge->power_off();
	if (!reboot_for_fault)
		hub_power_off();
	boot_stage(BOOT_STAGE("end "));
	reset_now();
}

/* Hardware the firmware depends on is gone: leave a record for the next
 * boot and reset at once, as anything more could hang on the same bus. */
void reboot_fatal(const char *what)
{
	uint32_t lr = (uint32_t)(uintptr_t)__builtin_return_address(0);
	fault_record(what, lr, lr, (uint32_t)(uintptr_t)__builtin_frame_address(0), NULL);
	reboot_for_fault = true;
	reset_now();
}
