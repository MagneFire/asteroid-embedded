/* What main does for this SoC, and its memory map. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/mmu.h"
#include "log.h"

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

/* Unused debug UART0 left running by u-boot. */
#define KPS_UARTB_CLKGATE 0x400
#define UARTB_GATES_SW    (BIT(1) | BIT(3))
#define KPS_APB1_SOFTRST  0x18
#define UARTB_SOFT_RSTN   BIT(0)

/* Clocks u-boot leaves running that the vendor kernel stops at boot.
 * For each, bit 0 is the bus clock, bit 2 the peripheral clock, and the
 * bit above each picks software over hardware gating. */
#define KPM_SDIO1_CLKGATE     0x358
#define SDIO1_SOFT_RSTN       BIT(6)
#define KPS_SPUM_SEC_CLKGATE  0x300
#define KPS_SPUM_OPEN_CLKGATE 0x304
#define KPS_TIMERS_CLKGATE    0x434
#define GATE_BUS_SW           BIT(1)
#define GATE_SW               BIT(3)

#define CHIPREG_RAM_STBY_RET_OVERRIDE (CHIPREG_BASE + 0x48)
#define RAM_STBY_ENABLE               0x7fu

void soc_memory_map(void)
{
	mmu_map(DRAM_BASE, DRAM_END, MMU_RAM);
	mmu_map(RAMOOPS_BASE & ~0xfffffu, (RAMOOPS_BASE + RAMOOPS_SIZE + 0xfffffu) & ~0xfffffu,
		MMU_RAM_UNCACHED);
	/* What the V3D reads and writes, which it does not see through the cache. */
	mmu_map(GPU_BASE, GPU_BASE + GPU_SIZE, MMU_RAM_UNCACHED);
	/* The hub with the memory the restart reason is in, the always-on
	 * blocks, multimedia, the slave and master peripherals and the
	 * processor's own. */
	mmu_map(0x34000000, 0x34100000, MMU_DEVICE);
	mmu_map(0x3a000000, 0x3a100000, MMU_DEVICE);
	mmu_map(0x3ac00000, 0x3ae00000, MMU_DEVICE);
	mmu_map(CP_RAM_BASE, IPC_BASE, MMU_READONLY);
	mmu_map(IPC_BASE, IPC_BASE + IPC_SIZE, MMU_RAM_UNCACHED);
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

/* The unused debug UART0 is left clocked by u-boot. */
static void debug_uart_off(void)
{
	rst_assert(KPS_RST_BASE, KPS_APB1_SOFTRST, UARTB_SOFT_RSTN, true);
	ccu_unlock(KPS_CCU_BASE);
	writel(readl(KPS_CCU_BASE + KPS_UARTB_CLKGATE) | UARTB_GATES_SW,
	       KPS_CCU_BASE + KPS_UARTB_CLKGATE);
	ccu_gate(KPS_CCU_BASE, KPS_UARTB_CLKGATE, BIT(2), BIT(18), false);
	ccu_gate(KPS_CCU_BASE, KPS_UARTB_CLKGATE, BIT(0), BIT(16), false);
	ccu_lock(KPS_CCU_BASE);
}

/* SDIO1 has nothing on it. The crypto engines and the slave timers are
 * left with their bus clocks gated by hardware, as the vendor does. */
static void unused_clocks_off(void)
{
	rst_assert(KPM_RST_BASE, KPM_AHB_MST_SOFTRST, SDIO1_SOFT_RSTN, true);
	ccu_unlock(KPM_CCU_BASE);
	writel(readl(KPM_CCU_BASE + KPM_SDIO1_CLKGATE) | GATE_BUS_SW | GATE_SW,
	       KPM_CCU_BASE + KPM_SDIO1_CLKGATE);
	bool off = true;
	for (int bit = 4; bit >= 0; bit -= 2)
		off &= ccu_gate(KPM_CCU_BASE, KPM_SDIO1_CLKGATE, BIT(bit), BIT(16 + bit), false);
	ccu_lock(KPM_CCU_BASE);
	if (!off)
		log_printf("sdio1: clocks still run, gate %08lx\n",
			   readl(KPM_CCU_BASE + KPM_SDIO1_CLKGATE));

	static const uint16_t kps[] = { KPS_SPUM_SEC_CLKGATE, KPS_SPUM_OPEN_CLKGATE,
					KPS_TIMERS_CLKGATE };
	ccu_unlock(KPS_CCU_BASE);
	for (unsigned i = 0; i < ARRAY_SIZE(kps); i++) {
		uint32_t gate = KPS_CCU_BASE + kps[i];
		writel((readl(gate) & ~GATE_BUS_SW) | GATE_SW, gate);
		if (!ccu_gate(KPS_CCU_BASE, kps[i], BIT(2), BIT(18), false))
			log_printf("boot: clock still runs, gate %08lx %08lx\n", gate, readl(gate));
	}
	ccu_lock(KPS_CCU_BASE);
}

void soc_board_init(void)
{
	for (const struct board_pad *p = board->pads; p && p->off; p++)
		pad_write(p->off, p->value);
	for (unsigned i = 0; i < sizeof board->gpios_low && board->gpios_low[i]; i++)
		drive_low(board->gpios_low[i]);
	writel(readl(CHIPREG_RAM_STBY_RET_OVERRIDE) | RAM_STBY_ENABLE,
	       CHIPREG_RAM_STBY_RET_OVERRIDE);
	wifi_off();
	debug_uart_off();
	unused_clocks_off();
	bcmpmu_init();
	log_printf("boot: %s\n", boot_get_reason());
}
