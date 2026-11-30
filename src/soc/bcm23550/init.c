/* What main does for this SoC, and its memory map. */
#include "asteroid.h"

#define GPIO_WLAN_REG_ON 3
#define PAD_MMC1CK       0x138
#define PAD_MMC1DAT3     0x14c
#define PAD_PULL_UP      BIT(5)
#define PAD_PULL_DOWN    BIT(6)

/* The bus, card and sleep clocks' enables are bits 0, 2 and 4, each
 * with its status 16 bits up. */
#define KPM_SDIO3_CLKGATE   0x364
#define SDIO3_GATES_SW      (BIT(1) | BIT(3))
#define KPM_AHB_MST_SOFTRST 0x08
#define SDIO3_SOFT_RSTN     BIT(9)

void soc_memory_map(void)
{
	mmu_map(DRAM_BASE, DRAM_END, MMU_RAM);
	mmu_map(RAMOOPS_BASE & ~0xfffffu, (RAMOOPS_BASE + RAMOOPS_SIZE + 0xfffffu) & ~0xfffffu,
		MMU_RAM_UNCACHED);
	/* The hub with the memory the restart reason is in, the always-on
	 * blocks, multimedia, the slave and master peripherals and the
	 * processor's own. */
	mmu_map(0x34000000, 0x34100000, MMU_DEVICE);
	mmu_map(0x35000000, 0x35400000, MMU_DEVICE);
	mmu_map(0x3c000000, 0x3c300000, MMU_DEVICE);
	mmu_map(0x3e000000, 0x3e100000, MMU_DEVICE);
	mmu_map(0x3f000000, 0x3f200000, MMU_DEVICE);
	mmu_map(0x3fe00000, 0x3ff00000, MMU_DEVICE);
}

void soc_init(void)
{
	/* u-boot dumps the memory after a reset it has no reason for, so
	 * one from a hang this early stops in fastboot instead. */
	reboot_set_reason(S1_REASON_FASTBOOT);
	cpu_clock_init();
	mmu_init();
	irq_ctrl_init();
	timer_init();
	gpio_init();
}

/* The output latch may not take a value while the pin is an input. */
static void drive_low(unsigned pin)
{
	gpio_set(pin, 0);
	gpio_config(pin, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_set(pin, 0);
}

/* The Wi-Fi half of the BCM43341 is not used: held off by its enable
 * line, with its SDIO lines pulled down, as pull-ups feed the chip
 * through them while it is off, and its controller in reset without
 * clocks. */
static void wifi_off(void)
{
	drive_low(GPIO_WLAN_REG_ON);
	for (uint32_t pad = PAD_MMC1CK; pad <= PAD_MMC1DAT3; pad += 4)
		pad_write(pad, (pad_read(pad) & ~PAD_PULL_UP) | PAD_PULL_DOWN);
	rst_assert(KPM_RST_BASE, KPM_AHB_MST_SOFTRST, SDIO3_SOFT_RSTN, true);
	ccu_unlock(KPM_CCU_BASE);
	writel(readl(KPM_CCU_BASE + KPM_SDIO3_CLKGATE) | SDIO3_GATES_SW,
	       KPM_CCU_BASE + KPM_SDIO3_CLKGATE);
	bool off = true;
	for (int bit = 4; bit >= 0; bit -= 2)
		off &= ccu_gate(KPM_CCU_BASE, KPM_SDIO3_CLKGATE, BIT(bit), BIT(16 + bit), false);
	ccu_lock(KPM_CCU_BASE);
	if (!off)
		log_printf("wifi: clocks still run, gate %08lx\n",
			   readl(KPM_CCU_BASE + KPM_SDIO3_CLKGATE));
}

void soc_board_init(void)
{
	for (const struct board_pad *p = board->pads; p && p->off; p++)
		pad_write(p->off, p->value);
	for (unsigned i = 0; i < sizeof board->gpios_low && board->gpios_low[i]; i++)
		drive_low(board->gpios_low[i]);
	wifi_off();
	bcmpmu_init();
	log_printf("boot: %s\n", boot_reason());
}
