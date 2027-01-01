/* The QCC1110, hoki's BG coprocessor: a Cortex-M0 with its sensors on an
 * I2C and an SPI bus, and the AP on an SPI slave. */
#ifndef SOC_H
#define SOC_H
#include <stdbool.h>
#include <stdint.h>
#include "memmap.h"

#define CLK_GATES       0xa0020034u
#define GATE_MASTERS    (1u << 2) /* DMA, SPI and I2C */
#define GATE_SLAVES     (1u << 4) /* SPI towards the AP */
#define GATE_TIMERS     (1u << 5)
#define SPI_MASTER_BASE 0x40010200u
#define I2C_BASE        0x40010230u
#define SPIS_BASE       0x40020000u

#define NVIC_ISER 0xe000e100u
#define NVIC_ICER 0xe000e180u
#define NVIC_ICPR 0xe000e280u
#define SCB_ICSR  0xe000ed04u
#define SCB_SCR   0xe000ed10u
#define SLEEPDEEP (1u << 2)

#define IRQ_WDT_BARK 0
#define IRQ_WAKE     1
#define IRQ_GPIO     2 /* the first of eight */
#define IRQ_SPIS     28
#define SOC_IRQS     32

/* Pads, named by what hoki has on them. */
#define PAD_CROWN_IRQ  0
#define PAD_IMU_IRQ    23
#define PAD_IMU_CS     26
#define PAD_SPI_MISO   27
#define PAD_SPI_MOSI   28
#define PAD_SPI_CLK    29
#define PAD_I2C_SDA    30
#define PAD_I2C_SCL    31
#define PAD_AP_IRQ     52 /* the AP's GPIO43 */
#define PAD_LOADER_IRQ 54 /* the secure world's app */
#define PAD_AP_CS      57
#define PAD_READY      61 /* the AP's GPIO44 */
#define PAD_CRASHED    62 /* the AP's GPIO72 */
#define PAD_FUNC_BUS   1
#define TIMER_RATE_HZ  32764

void clk_init(void);
/* The core's number of what it handles: 3 for a fault, 16 for the watchdog. */
unsigned irq_read_exception(void);
unsigned irq_read_active(void);
uint32_t irq_get_count(void);

enum sleep_depth {
	SLEEP_LIGHT,
	SLEEP_DEEP, /* only with the SPI slave suspended */
};

/* Waits for an interrupt or the time, unless is_busy says there is work.
 * Interrupts are masked while it is asked. */
void timer_sleep(uint32_t duration_ms, enum sleep_depth depth, bool (*is_busy)(void));
uint32_t timer_get_deep_ms(void);

void power_init(void);
bool power_can_sleep_deep(void);
uint32_t power_get_deep_sleeps(void);
/* Called with interrupts masked, until one is pending. */
void power_sleep_light(void);
void power_sleep_deep(void);
void fault_handler(void);
/* Tells the AP which exception it was and where, from the registers that
 * the core stacked for it. */
void soc_fail(const uint32_t *frame) __attribute__((noreturn));

int spi_write_read(const uint8_t *write_buf, unsigned write_len, uint8_t *read_buf,
		   unsigned read_len) __attribute__((warn_unused_result));
/* Until the next transfer. */
void spi_suspend(void);
void i2c_suspend(void);

/* The FIFOs towards the AP. spis_init starts them and then tells the
 * secure world's app and the AP that this firmware runs. */
void spis_init(void);
/* -EBUSY when they do not fit now. */
int spis_send(const uint32_t *words, unsigned count) __attribute__((warn_unused_result));
unsigned spis_receive(uint32_t *words, unsigned count_max) __attribute__((warn_unused_result));
bool spis_is_drained(void);
/* Suspends the slave once the AP is quiet, until its next access or spis_send. */
void spis_step_suspend(uint32_t now);
bool spis_is_suspended(void);
void spis_wake(void);
/* Lets go of the AP's interrupt line once that is so. */
void spis_poll(void);
/* In the status that the AP reads, laid out as in bg_proto.h. */
void spis_report_crash(unsigned exception, uint32_t address);
#endif
