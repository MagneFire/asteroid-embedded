/* With a charger in, S-Boot starts its charging mode unless INFORM2 has its magic. */
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "bt/bt.h"
#include "display/display.h"
#include "soc/mmu.h"
#include "sensors/hub.h"
#include "sensors/steps.h"
#include "storage/emmc.h"
#include "storage/update.h"
#include "usb/usb.h"
#include "events.h"
#include "log.h"
#include "sched.h"
#include "settings.h"

#define GICD_CTLR GICD_BASE

#define RAM_BOOT_DELAY_MS 2000
#define RAM_BOOT_BITE_MS  15000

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
	uint32_t mode = SBOOT_MODE_NORMAL;
	if (reboot_target == REBOOT_BOOTLOADER || (reboot_for_fault && board->crash_to_fastboot))
		mode = SBOOT_MODE_DOWNLOAD;
	else if (reboot_target == REBOOT_RECOVERY)
		mode = SBOOT_MODE_FOTA;
	writel(power_off ? 0 : SBOOT_REBOOT_MAGIC, PMU_INFORM(2));
	writel(power_off ? SBOOT_MODE_NORMAL : mode, PMU_INFORM(3));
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

static const uint8_t *next_kernel;

static bool ram_boot(uint32_t now)
{
	int ret = emmc_sleep(false);
	if (ret) {
		log_printf("reboot: image not started, the eMMC did not wake (%d)\n", ret);
		update_cancel_ram_boot();
		return false;
	}
	if (!cpu_clock_suspend()) {
		log_printf("reboot: image not started, the CPU clock is not set\n");
		cpu_clock_resume();
		update_cancel_ram_boot();
		return false;
	}
	log_printf("reboot: starting the image at %08lx\n", (uint32_t)(uintptr_t)next_kernel);
	settings_flush();
	events_flush();
	wdt_feed();
	hub_power_off();
	steps_poll();
	steps_save();
	wdt_feed();
	haptics_hold(true);
	if (bt_is_running()) {
		bt_host_stop();
		bt_stop();
	}
	wdt_feed();
	usb_stop();
	display_sleep();
	wdt_feed();
	ret = emmc_flush();
	if (ret)
		log_printf("reboot: the eMMC did not flush (%d)\n", ret);
	if (!cpu_clock_suspend()) {
		log_printf("reboot: the CPU clock is not set, starting the installed image\n");
		reboot();
	}
	wdt_arm(RAM_BOOT_BITE_MS, RAM_BOOT_BITE_MS, NULL);
	boot_stage(BOOT_STAGE("end "));
	irq_disable();
	irq_ctrl_init();
	timer_stop();
	ram_boot_jump(next_kernel, 0, NULL);
}

int soc_ram_boot(const uint8_t *kernel)
{
	static struct sched_task task = { .name = "ram boot", .run = ram_boot };
	if (!next_kernel && !sched_add(&task))
		return -EBUSY;
	next_kernel = kernel;
	sched_after(&task, time_ms(), RAM_BOOT_DELAY_MS);
	return 0;
}
