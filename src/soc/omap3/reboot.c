/* Reset and power-off. The bootloader reads a word in the scratchpad
 * after a reset: 'B', 'M' and a command, 'b' to stay in its fastboot,
 * nothing to start the installed system. The reset is the PRCM's
 * global software reset. Power-off is the PMIC's doing: a rising edge
 * on its watchdog input, a pin that is otherwise left unconnected. */
#include "asteroid.h"
#include "board/drivers.h"
#include "bt/bt.h"
#include "display/display.h"
#include "gpu/gpu.h"
#include "soc/mmu.h"
#include "storage/emmc.h"
#include "usb/usb.h"
#include "events.h"
#include "log.h"
#include "sched.h"
#include "settings.h"

#define BOOT_MODE(cmd) ((uint32_t)'B' << 24 | (uint32_t)'M' << 16 | (cmd))
#define RST_DPLL3      BIT(2)
#define PAD_WDI        0x142
#define GPIO_WDI       143

#define RAM_BOOT_DELAY_MS 2000
#define RAM_BOOT_BITE_MS  15000
#define I2C_WAIT_MS       500

static bool power_off;

void power_off_arm(void)
{
	power_off = true;
}

static void __attribute__((noreturn)) reset_now(void)
{
	irq_disable();
	dcache_clean_invalidate_all();
	cpu_supply_reset();
	if (power_off) {
		gpio_set(GPIO_WDI, 0);
		gpio_config(GPIO_WDI, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		pad_config(PAD_WDI, PAD_MODE_GPIO);
		/* With a cable in the chip comes straight back up otherwise. */
		if (vbus_is_present())
			delay_ms(500);
		gpio_set(GPIO_WDI, 1);
		delay_ms(1000);
	}
	writel(BOOT_MODE(reboot_target == REBOOT_BOOTLOADER ? 'b' : 0), CONTROL_SCRATCHPAD_BOOT);
	writel(readl(PRM_RSTCTRL) | RST_DPLL3, PRM_RSTCTRL);
	delay_ms(1000);
	wdt_arm(0, 100, NULL);
	for (;;)
		wfi();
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
	reset_now();
}

int soc_dload_mode(bool on)
{
	return -ENODEV;
}

void ram_boot_jump(const uint8_t *kernel, uint32_t machtype, const void *tree)
	__attribute__((noreturn));

/* A transfer that is cut off leaves its slave holding the bus. */
static void finish_i2c(void)
{
	uint32_t start_t = time_ms();
	for (;;) {
		irq_disable();
		if (!i2c_is_busy(1) && !i2c_is_busy(2) && !i2c_is_busy(3))
			return;
		if (time_ms() - start_t > I2C_WAIT_MS)
			return;
		irq_enable();
		for (unsigned bus = 1; bus <= 3; bus++)
			i2c_poll(bus);
	}
}

static const uint8_t *next_kernel;

static bool ram_boot(uint32_t now)
{
	log_printf("reboot: starting the image at %08lx\n", (uint32_t)(uintptr_t)next_kernel);
	settings_flush();
	events_flush();
	wdt_feed();
	haptics_hold(true);
	if (bt_is_running()) {
		bt_host_stop();
		bt_stop();
	}
	wdt_feed();
	usb_stop();
	gpu_suspend();
	display_sleep();
	wdt_feed();
	int ret = emmc_flush();
	if (ret && ret != -ENODEV)
		log_printf("reboot: the eMMC did not flush (%d)\n", ret);
	finish_i2c();
	cpu_clock_set_idle(false);
	cpu_clock_set_mode(CPU_CLOCK_FAST);
	cpu_supply_reset();
	wdt_arm(RAM_BOOT_BITE_MS, RAM_BOOT_BITE_MS, NULL);
	writel(BOOT_MODE(0), CONTROL_SCRATCHPAD_BOOT);
	void *tree = (void *)NEXT_TREE_BASE;
	if (!boot_copy_tree(tree))
		tree = NULL;
	boot_stage(BOOT_STAGE("end "));
	irq_ctrl_init();
	timer_stop();
	ram_boot_jump(next_kernel, boot_get_machtype(), tree);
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
