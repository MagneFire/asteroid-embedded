/* Starts an image from RAM. It finds the panel and USB powered, as it does
 * after the bootloader. */
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "bt/bt.h"
#include "display/display.h"
#include "gpu/gpu.h"
#include "soc/mmu.h"
#include "storage/emmc.h"
#include "storage/update.h"
#include "usb/usb.h"
#include "usb/usb_port.h"
#include "events.h"
#include "log.h"
#include "sched.h"
#include "settings.h"

#define RAM_BOOT_DELAY_MS 2000
#define RAM_BOOT_BITE_S   15

extern char __image_end[];

static const uint8_t *next_kernel;

static bool ram_boot(uint32_t now)
{
	int ret = emmc_sleep(false);
	if (ret) {
		log_printf("reboot: image not started, the eMMC did not wake (%d)\n", ret);
		update_cancel_ram_boot();
		return false;
	}
	log_printf("reboot: starting the image at %08lx\n", (uint32_t)(uintptr_t)next_kernel);
	settings_flush();
	events_flush();
	wdt_feed();
	haptics_hold(true);
	if (bt_is_running()) {
		bt_host_stop();
		bt_stop();
	}
	/* The image loads the core's firmware again. */
	if (!wcnss_stop()) {
		log_printf("reboot: image not started, the WCNSS did not stop\n");
		reboot();
	}
	wdt_feed();
	usb_stop();
	const char *fail = usb_port_restore();
	if (fail)
		log_printf("reboot: USB left off: %s\n", fail);
	gpu_suspend();
	if (!display_is_showing())
		display_wake();
	display_set_idle(false);
	wdt_feed();
	ret = emmc_flush();
	if (ret)
		log_printf("reboot: the eMMC did not flush (%d)\n", ret);
	cpu_clock_set_mode(CPU_CLOCK_FAST);
	wdt_arm(RAM_BOOT_BITE_S * 1000, RAM_BOOT_BITE_S * 1000, NULL);
	ret = pmic_arm_watchdog(RAM_BOOT_BITE_S);
	if (ret)
		log_printf("reboot: no PMIC watchdog (%d)\n", ret);
	/* A watchdog reset then starts the installed image. */
	dload_clear();
	const void *tree = boot_get_tree();
	boot_stage(BOOT_STAGE("end "));
	irq_disable();
	irq_ctrl_init();
	timer_stop();
	uint32_t code_end = ((uint32_t)(uintptr_t)__image_end + 0xfffff) & ~0xfffffu;
	mmu_map_now(phys_offset, phys_offset + code_end, phys_offset, MMU_RAM);
	ram_boot_jump((const uint8_t *)(uintptr_t)dma_addr(next_kernel), boot_get_machtype(),
		      tree ? (const void *)(uintptr_t)dma_addr(tree) : NULL);
}

int soc_ram_boot(const uint8_t *kernel)
{
	static struct sched_task task = { .name = "ram boot", .run = ram_boot };
	if (chip != &chip_8009)
		return -ENODEV;
	if (!next_kernel && !sched_add(&task))
		return -EBUSY;
	next_kernel = kernel;
	sched_after(&task, time_ms(), RAM_BOOT_DELAY_MS);
	return 0;
}
