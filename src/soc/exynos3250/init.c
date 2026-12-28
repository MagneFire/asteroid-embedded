#include "asteroid.h"
#include "board/board.h"
#include "soc/max77836.h"
#include "soc/mmu.h"
#include "config.h"
#include "log.h"

void soc_memory_map(void)
{
	mmu_map(DRAM_BASE, DRAM_END, MMU_RAM);
	mmu_map(RAMOOPS_BASE & ~0xfffffu, (RAMOOPS_BASE + RAMOOPS_SIZE + 0xfffffu) & ~0xfffffu,
		MMU_RAM_UNCACHED);
	mmu_map(0x02000000, 0x02100000, MMU_DEVICE);
	mmu_map(0x10000000, 0x14000000, MMU_DEVICE);
}

void soc_init(void)
{
	reboot_init();
	cpu_clock_init();
	mmu_init();
	irq_ctrl_init();
	timer_init();
	/* u-boot leaves its fastboot gadget on the bus. */
	usb_port_detach();
}

void watchdog_test(void)
{
	log_printf("hang: waiting for the watchdog\n");
	irq_disable();
	for (;;)
		;
}

void soc_board_init(void)
{
	log_printf("boot: %s\n", boot_get_reason());
	log_printf("wdt: counts at %lu Hz\n", wdt_get_hz());
	/* Before what can hang, for the watchdog's reset. */
	if (board->crash_to_fastboot)
		reboot_reason_fastboot();
	cpu_clock_scale_init();
	if (!board_assumed)
		max77836_init();
	unused_init();
}
