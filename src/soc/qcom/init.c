/* What main does for this SoC. */
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "soc/mmu.h"
#include "log.h"

static int scm;

void soc_init(void)
{
	boot_stage(BOOT_STAGE("chip"));
	chip_init();
	boot_stage(BOOT_STAGE("clk "));
	cpu_clock_init();
	boot_stage(BOOT_STAGE("mmu "));
	mmu_init();
	boot_stage(BOOT_STAGE("irq "));
	irq_ctrl_init();
	boot_stage(BOOT_STAGE("tmr "));
	timer_init();
	boot_stage(BOOT_STAGE("dld "));
	dload_clear();
	boot_stage(BOOT_STAGE("scm "));
	scm = scm_wdog_debug_disable();
}

void soc_board_init(void)
{
	if (phys_offset && board->hole_end > HOLE_8009_END)
		mmu_unmap(HOLE_8009_END, board->hole_end);
	spmi_init();
	pmic_init();
	if (rpm_init()) {
		rpm_bus_votes();
		rpm_sleep_votes();
		rpm_unused_rails_off();
	}
	log_printf("spmi arbiter %08lx, %s, scm %d\n", spmi_get_version(), boot_get_reason(), scm);
	if (board->crash_to_fastboot)
		reboot_reason_fastboot();
	for (unsigned i = 0; i < sizeof board->gpios_low && board->gpios_low[i]; i++) {
		gpio_set(board->gpios_low[i], 0);
		gpio_config(board->gpios_low[i], 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	}
	board_power_off_chips();
}
