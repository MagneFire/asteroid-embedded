/* Exynos 3250 register map used by the firmware. */
#ifndef SOC_H
#define SOC_H
#include "memmap.h"

#define UI_HEAP_START UI_HEAP_BASE
#define UI_HEAP_END   (UI_HEAP_BASE + UI_HEAP_SIZE)

#define PMU_BASE   0x10020000u
#define CMU_BASE   0x10030000u
#define MCT_BASE   0x10050000u
#define WDT_BASE   0x10060000u
#define FIMD_BASE  0x11c00000u
#define DSIM_BASE  0x11c80000u
#define DWC2_BASE  0x12480000u
#define MSHC0_BASE 0x12510000u
#define UPHY_BASE  0x125b0000u
#define ADC_BASE   0x126c0000u
#define GICD_BASE  0x10481000u
#define GICC_BASE  0x10482000u

#define PINCTRL1_BASE 0x11000000u /* gpe, gpk, gpl, gpm and the wake-up banks gpx */
#define PINCTRL0_BASE 0x11400000u /* gpa to gpd */
#define I2C_BASE(n)   (0x13860000u + 0x10000u * (n))
#define UART_BASE(n)  (0x13800000u + 0x10000u * (n))
#define SPI_BASE(n)   (0x13920000u + 0x10000u * (n))

#define CMU_GATE_IP_PERIR (CMU_BASE + 0x8960u)
#define GATE_MCT          BIT(13)
#define GATE_WDT          BIT(14)
#define CMU_GATE_IP_FSYS  (CMU_BASE + 0xc940u)
#define GATE_SDMMC0       BIT(5)
#define GATE_USBOTG       BIT(13)
#define GATE_TSADC        BIT(20)
#define CMU_GATE_IP_PERIL (CMU_BASE + 0xc950u)
#define GATE_UART(n)      BIT(n)
#define GATE_I2C(n)       BIT(6 + (n))
#define GATE_SPI(n)       BIT(16 + (n))
#define CMU_MPLL_CON0     (CMU_BASE + 0xc110u)
#define CMU_SRC_TOP1      (CMU_BASE + 0xc214u)
#define CMU_DIV_TOP       (CMU_BASE + 0xc510u)

#define PMU_EINT_WAKEUP_MASK (PMU_BASE + 0x604u) /* gpx0-0 to gpx3-7, set masks */

#define PMU_USBPHY_CONTROL (PMU_BASE + 0x704u)
#define USBPHY_ENABLE      BIT(0) /* clear isolates the PHY */

/* S-Boot reads a magic word from INFORM2 and the mode to boot in from INFORM3. */
#define PMU_SWRESET           (PMU_BASE + 0x400u)
#define PMU_RST_STAT          (PMU_BASE + 0x404u)
#define PMU_WDT_RESET_DISABLE (PMU_BASE + 0x408u)
#define PMU_WDT_RESET_MASK    (PMU_BASE + 0x40cu)
#define PMU_SYS_WDTRESET      BIT(20)
#define PMU_INFORM(n)         (PMU_BASE + 0x800u + 4u * (n))
#define PMU_PS_HOLD_CONTROL   (PMU_BASE + 0x330cu)
#define PS_HOLD_HIGH          BIT(8)
#define SBOOT_REBOOT_MAGIC    0x12345678u
#define SBOOT_MODE_NORMAL     0x12345670u
#define SBOOT_MODE_DOWNLOAD   0x12345671u
#define SBOOT_MODE_FOTA       0x12345675u /* starts the recovery partition */

#define IRQ_MCT_G0  250u
#define IRQ_WDT     256u
#define USB_IRQ     173u
#define IRQ_UART(n) (141u + (n))
#define IRQ_GPX0(n) (64u + (n))
#define IRQ_GPX1(n) (72u + (n))
#define IRQ_GPX23   80u
#define IRQ_EINTG_1 257u /* pin controller 1 */
#define IRQ_EINTG_0 272u /* pin controller 0 */

#define XUSBXTI_HZ 24000000u

/* Where the secure side and S-Boot look for the resume address. */
#define SYSRAM_NS         0x0205f000
#define SYSRAM_SLEEP_FLAG 0x0c
#define SYSRAM_AFTR_FLAG  0x20
#define WDT_COUNT_MAX     0xffff
#define WDT_CON_GUARD     0xff39

#define SOC_SOFT_COMPOSE 1
#define SOC_GIC_SAVE     1

#define RAMOOPS_CONSOLE_BASE RAMOOPS_BASE
#define RAMOOPS_CONSOLE_SIZE 0x10000u
#define RAMOOPS_RECORD_BASE  (RAMOOPS_BASE + RAMOOPS_CONSOLE_SIZE)
#define RAMOOPS_RECORD_SIZE  0x1000u
#define RAMOOPS_RECORD_MAX   RAMOOPS_RECORD_SIZE
#define RAMOOPS_STAGE_BASE   (RAMOOPS_RECORD_BASE + RAMOOPS_RECORD_SIZE)

#define GPIO_COUNT 256u /* 8 per bank, from bank 1: 0 is no pin */
/* The S2MPS14's registers, then from 0x100 its RTC's. */
#define PMIC_ADDR_MAX 0x1ffu

#define I2C_GPIO_BUS 8u

/* The S2MPS14's LDO1 to LDO25, its 32 kHz output, then the MAX77836's two LDOs. */
#define REGULATOR_S2MPS14_BT_32KHZ 90u
#define REGULATOR_MAX77836_LDO(n)  (100u + (n))

#ifndef __ASSEMBLER__
enum gpio_bank {
	BANK_GPA0 = 1,
	BANK_GPA1,
	BANK_GPB,
	BANK_GPC0,
	BANK_GPC1,
	BANK_GPD0,
	BANK_GPD1,
	BANK_GPE0,
	BANK_GPE1,
	BANK_GPE2,
	BANK_GPK0,
	BANK_GPK1,
	BANK_GPK2,
	BANK_GPL0,
	BANK_GPM0,
	BANK_GPM1,
	BANK_GPM2,
	BANK_GPM3,
	BANK_GPM4,
	BANK_GPX0,
	BANK_GPX1,
	BANK_GPX2,
	BANK_GPX3,
	BANK_COUNT
};

#define GPIO_PIN(bank, n) ((bank) * 8u + (n))
#define GPA0(n)           GPIO_PIN(BANK_GPA0, n)
#define GPA1(n)           GPIO_PIN(BANK_GPA1, n)
#define GPB(n)            GPIO_PIN(BANK_GPB, n)
#define GPD0(n)           GPIO_PIN(BANK_GPD0, n)
#define GPD1(n)           GPIO_PIN(BANK_GPD1, n)
#define GPE0(n)           GPIO_PIN(BANK_GPE0, n)
#define GPE1(n)           GPIO_PIN(BANK_GPE1, n)
#define GPE2(n)           GPIO_PIN(BANK_GPE2, n)
#define GPK0(n)           GPIO_PIN(BANK_GPK0, n)
#define GPL0(n)           GPIO_PIN(BANK_GPL0, n)
#define GPM4(n)           GPIO_PIN(BANK_GPM4, n)
#define GPX0(n)           GPIO_PIN(BANK_GPX0, n)
#define GPX1(n)           GPIO_PIN(BANK_GPX1, n)
#define GPX2(n)           GPIO_PIN(BANK_GPX2, n)
#define GPX3(n)           GPIO_PIN(BANK_GPX3, n)

void reboot_init(void);
void reboot_last_reset(char *buf, size_t size);
void reset_reason_format(char *buf, size_t size, uint32_t rst_stat);
void wdt_tick(void);
uint32_t wdt_get_hz(void);
void __attribute__((noreturn)) watchdog_test(void);
void usb_port_detach(void);
uint32_t gic_cpu_save(void);
void gic_cpu_restore(uint32_t ppis);
bool s2mps14_init(unsigned rev);
bool s2mps14_is_present(void);
bool s2mps14_read_cpu_supply(uint8_t *sel);
int s2mps14_set_cpu_supply(uint8_t sel) __attribute__((warn_unused_result));
void unused_init(void);
void unused_command(const char *args, say_fn say);
void unused_resume(void);
void core1_stop(void);
bool core1_start(void);
bool rtc_refresh(uint32_t *secs);
/* Moves the last PMIC reading along with a timer_advance. */
void rtc_advance(uint32_t elapsed_ms);
struct sleep_clock;
void rtc_catch_up(const struct sleep_clock *anchor);
bool s2mps14_set_alarm(uint32_t in_s, uint32_t *now);
uint32_t timer_get_left_ms(void);
void timer_restart(uint64_t count);
void timer_advance(uint32_t elapsed_ms);
void timer_stop(void);
bool wdt_is_armed(void);
void wdt_guard(void);
uint32_t wdt_get_guard_ms(void);
/* Its reset stays masked until resume.S or wdt_unguard. */
void wdt_sleep(void);
void wdt_unguard(bool was_armed);
void gpio_sleep_save(void);
void gpio_sleep_restore(void);
uint32_t gpio_get_wake_mask(void);
void gpio_wake_clear(void);
void i2c_resume(void);
void spi_resume(void);
void uart_resume(void);
void gic_save(void);
void gic_restore(void);
#define SOC_IDLE_STATUS 1
void cpu_idle_status(say_fn say);
#define SOC_IDLE_TEXT 1
void cpu_idle_text(char *buf, size_t size);
void cpu_clock_scale_init(void);
bool cpu_clock_boot_supply(void);
bool cpu_clock_suspend(void);
void cpu_clock_resume(void);
void cpu_clock_command(const char *args, say_fn say);
uint32_t cmu_read_mpll_hz(void);
uint32_t cmu_read_mpll_pre_hz(void);
/* In tenths of a degree. */
bool pmic_measure_battery_temp(int *decidegrees);
#endif
#endif
