/* Reset and power-off. u-boot reads a reason behind a magic word from
 * memory that outlasts the reset, and puts "not set" there on every
 * boot, which makes it dump the memory after the next reset: the reason
 * is always written before one. The reset is the root reset manager's
 * chip reset, power-off the PMU's. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/mmu.h"
#include "events.h"
#include "log.h"
#include "settings.h"

#define GICD_CTLR           GICD_BASE
#define CHIP_SOFT_RSTN      (ROOT_RST_BASE + 0x04)
#define KPM_SDIO2_CLKGATE   (KPM_CCU_BASE + 0x35c)
#define SDIO2_GATE_EN       0x0fu
#define SDIO2_GATE_RUNS     (BIT(16) | BIT(18))
#define SDIO2_CTRL1         (SDIO2_BASE + 0x2c)
#define SDIO2_CTRL1_SDCLKEN BIT(2)

static bool power_off;

/* Hynix eMMC parts can lock up across a reset if SDCLK is cut abruptly.
 * Timer-independent so fault resets cannot hang here. */
static void stop_emmc_clock(void)
{
	writel((readl(KPM_CCU_BASE) & BIT(31)) | CCU_WR_ACCESS_KEY, KPM_CCU_BASE);
	writel(readl(KPM_SDIO2_CLKGATE) | SDIO2_GATE_EN, KPM_SDIO2_CLKGATE);
	for (unsigned i = 0; i < 100000; i++) {
		if ((readl(KPM_SDIO2_CLKGATE) & SDIO2_GATE_RUNS) == SDIO2_GATE_RUNS) {
			writel(readl(SDIO2_CTRL1) & ~SDIO2_CTRL1_SDCLKEN, SDIO2_CTRL1);
			dsb();
			return;
		}
	}
}

void reboot_set_reason(uint32_t reason)
{
	writel(S1_RESTART_MAGIC, S1_RESTART_BASE);
	writel(reason, S1_RESTART_BASE + 4);
	dsb();
}

void reboot_reason_fastboot(void)
{
	reboot_set_reason(S1_REASON_FASTBOOT);
}

/* The PMU is told once the settings are written, by the reset. */
void power_off_arm(void)
{
	power_off = true;
}

static void __attribute__((noreturn)) reset_now(void)
{
	irq_disable();
	bool fastboot = reboot_target == REBOOT_BOOTLOADER ||
			(reboot_for_fault && board->crash_to_fastboot);
	reboot_set_reason(fastboot                         ? S1_REASON_FASTBOOT :
			  reboot_target == REBOOT_RECOVERY ? S1_REASON_RECOVERY :
							     S1_REASON_NORMAL);
	cpu_idle_reset();
	dcache_clean_invalidate_all();
	if (power_off) {
		bcmpmu_power_off();
		delay_ms(1000);
	} else if (!reboot_for_fault) {
		bcmpmu_shutdown();
	}
	writel(0, GICD_CTLR);
	stop_emmc_clock();
	writel((readl(ROOT_RST_BASE) & BIT(31)) | CCU_WR_ACCESS_KEY, ROOT_RST_BASE);
	writel(readl(CHIP_SOFT_RSTN) & ~BIT(0), CHIP_SOFT_RSTN);
	for (;;)
		;
}

void reboot(void)
{
	settings_flush();
	events_flush();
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

int soc_dload_mode(bool on)
{
	return -ENODEV;
}

int soc_ram_boot(const uint8_t *kernel)
{
	return -ENODEV;
}
