#ifndef ASTEROID_H
#define ASTEROID_H
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
typedef void (*say_fn)(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#include "soc.h"

#define BIT(n)        (1u << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static inline uint32_t readl(uint32_t addr)
{
	return *(volatile uint32_t *)(uintptr_t)addr;
}

static inline void writel(uint32_t value, uint32_t addr)
{
	*(volatile uint32_t *)(uintptr_t)addr = value;
}

static inline uint16_t readw(uint32_t addr)
{
	return *(volatile uint16_t *)(uintptr_t)addr;
}

static inline void writew(uint16_t value, uint32_t addr)
{
	*(volatile uint16_t *)(uintptr_t)addr = value;
}

/* False when the bits of mask do not read as want within the timeout.
 * Needs timer_init, and does not feed the watchdog. */
bool reg_wait(uint32_t addr, uint32_t mask, uint32_t want, uint32_t timeout_us);

#ifndef __arm__
static inline void dsb(void)
{
	__sync_synchronize();
}

static inline void dmb(void)
{
	__sync_synchronize();
}

static inline void isb(void)
{
}

static inline void wfi(void)
{
}
#else
static inline void dsb(void)
{
	__asm__ volatile("dsb" ::: "memory");
}

static inline void dmb(void)
{
	__asm__ volatile("dmb" ::: "memory");
}

static inline void isb(void)
{
	__asm__ volatile("isb" ::: "memory");
}

static inline void wfi(void)
{
	__asm__ volatile("wfi" ::: "memory");
}
#endif

/* Keeps the compiler from moving memory accesses across it. Interrupts
 * all run on this one core, so this is enough to order a ring buffer's
 * data against the index that hands it between a handler and the main
 * loop: write the data, then the index; read the index, then the data,
 * then give the slot back. */
static inline void barrier(void)
{
	__asm__ volatile("" ::: "memory");
}

extern char _start[];

/* lib */
int vsnprintf(char *buf, size_t size, const char *fmt, va_list args)
	__attribute__((format(printf, 3, 0)));
int snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
/* A temperature as "-0.5", in a buffer that the next call reuses. */
const char *fmt_decidegrees(int decidegrees);
unsigned long strtoul(const char *text, char **end, int base);

/* soc */
/* How far above the firmware's addresses DRAM really is. Whatever hands
 * a buffer to hardware gives it dma_addr. */
extern uint32_t phys_offset;

static inline uint32_t dma_addr(const volatile void *ptr)
{
	return (uint32_t)(uintptr_t)ptr + phys_offset;
}

static inline void *dma_ptr(uint32_t addr)
{
	return (void *)(uintptr_t)(addr - phys_offset);
}

/* The layer the UI draws a panel into, on a SoC that has them. */
static inline uint32_t *ui_get_layer(unsigned panel)
{
	return (uint32_t *)(uintptr_t)(UI_LAYER_BASE + panel * UI_LAYER_STRIDE);
}

void cpu_clock_init(void);
void cpu_clock_log(void);

enum cpu_clock_mode {
	CPU_CLOCK_FAST,
	CPU_CLOCK_SLOW
};

void cpu_clock_set_mode(enum cpu_clock_mode mode);
/* Awake with nothing to draw: a SoC that can run slower meanwhile does. */
void cpu_clock_set_idle(bool enabled);
bool cpu_clock_is_slow(void);
void cpu_clock_park(void);
void cpu_clock_unpark(void);

/* The SoC's sleep states: set up, then each idle pass waits for an
 * interrupt in the deepest state the caller allows. A wake pin is a
 * line that has to end a deep state. */
bool cpu_idle_init(void);
void cpu_idle(bool cluster);

/* The deepest idle state cpu_idle may use, for testing. */
enum idle_level {
	IDLE_WFI,
	IDLE_CORE,
	IDLE_GDHS,
	IDLE_CLUSTER
};

void cpu_idle_limit(enum idle_level level);

enum wake_pin_level {
	WAKE_PIN_OFF,
	WAKE_PIN_LOW,
	WAKE_PIN_HIGH
};

void wake_pin_set(unsigned pin, enum wake_pin_level level);
void wake_pin_falling(unsigned pin, bool on);
/* Whether the touch line ends a deep sleep. */
void wake_pin_touch(bool on);
void cpu_idle_stats(uint32_t *collapses, uint32_t *cluster_collapses, uint32_t *bailouts);
void irq_ctrl_init(void);
void irq_attach(unsigned irq, void (*handler)(void));
void irq_set_edge(unsigned irq);
void irq_detach(unsigned irq);
void irq_mask(unsigned irq);
void irq_unmask(unsigned irq);
#define GPIO_INPUT     0
#define GPIO_OUTPUT    1
#define GPIO_PULL_NONE 0
#define GPIO_PULL_DOWN 1
#define GPIO_PULL_UP   3
void gpio_config(unsigned gpio, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma);
unsigned gpio_get(unsigned gpio);
void gpio_set(unsigned gpio, unsigned value);
/* The pin's configuration as the SoC keeps it, for the console. */
uint32_t gpio_read_raw_config(unsigned gpio);
/* -ENODEV when no device answers at the address, -EBUSY while a transfer
 * is running. */
int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
	__attribute__((warn_unused_result));
int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	     uint8_t *read_buf, unsigned read_len);

static inline int i2c_reg_read(unsigned bus, uint8_t addr, uint8_t reg, void *buf, unsigned len)
{
	return i2c_xfer(bus, addr, &reg, 1, buf, len);
}

static inline int i2c_reg_write(unsigned bus, uint8_t addr, uint8_t reg, uint8_t value)
{
	const uint8_t bytes[2] = { reg, value };
	return i2c_xfer(bus, addr, bytes, 2, NULL, 0);
}

typedef void (*i2c_done_fn)(int err, void *ctx);
/* What i2c_start and i2c_xfer return for a transfer the controller
 * cannot do, such as one longer than it takes, before using the bus. */
#define I2C_REFUSED (-EINVAL)
int i2c_start(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	      uint8_t *read_buf, unsigned read_len, i2c_done_fn done, void *ctx)
	__attribute__((warn_unused_result));
bool i2c_is_busy(unsigned bus);
/* How long a slave may hold the clock on a transfer this master has on
 * the bus before it is given up, beyond the usual 20 ms; 0 for none. */
void i2c_set_timeout(unsigned bus, uint32_t stretch_ms);
void i2c_poll(unsigned bus);
/* SPI master on a QUP block, mode 0-3 (bit 1 CPOL, bit 0 CPHA), the clock the
 * nearest rate not above rate_hz; pins are mosi, miso, clk. Chip select is the
 * caller's pin. spi_xfer clocks len bytes full duplex: tx_buf NULL sends 0xff,
 * rx_buf NULL drops the input. */
int spi_init(unsigned qup, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t rate_hz)
	__attribute__((warn_unused_result));
int spi_xfer(unsigned qup, const uint8_t *tx_buf, uint8_t *rx_buf, unsigned len);
int uart_init(unsigned uart, unsigned first_gpio, unsigned func, uint32_t baud, bool flow)
	__attribute__((warn_unused_result));
int uart_set_baud(unsigned uart, uint32_t baud);
int uart_write(unsigned uart, const uint8_t *data, unsigned len);
unsigned uart_read(unsigned uart, uint8_t *buf, unsigned len);
void uart_hold_rfr(unsigned uart, bool hold);
bool uart_is_cts_active(unsigned uart);
void uart_stop(unsigned uart);
bool uart_is_idle(unsigned uart);
void uart_hold_rx(unsigned uart, bool hold);

struct uart_stats {
	uint32_t rx_bytes, tx_bytes;
	/* Lost in the FIFO, received wrong, and lost with the ring full. */
	uint32_t overruns, errors, dropped;
	/* Times the ring was full and the FIFO held the rest. */
	uint32_t holds;
};

/* All 0 for a UART that is not there. */
void uart_get_stats(unsigned uart, struct uart_stats *stats);

static inline uint32_t uart_sum_errors(const struct uart_stats *stats)
{
	return stats->overruns + stats->errors + stats->dropped;
}

#define GPIO_IRQ_LEVEL_LOW    0
#define GPIO_IRQ_LEVEL_HIGH   1
#define GPIO_IRQ_EDGE_FALLING 2
#define GPIO_IRQ_EDGE_RISING  3
#define GPIO_IRQ_EDGE_BOTH    4
void gpio_irq_init(void);
void gpio_irq_config(unsigned gpio, unsigned type, void (*fn)(unsigned gpio));
void gpio_irq_set_enabled(unsigned gpio, bool enabled);

static inline void gpio_irq_enable(unsigned gpio)
{
	gpio_irq_set_enabled(gpio, true);
}

static inline void gpio_irq_disable(unsigned gpio)
{
	gpio_irq_set_enabled(gpio, false);
}

void gpio_irq_ack(unsigned gpio);
void irq_enable(void);
void irq_disable(void);
uint32_t irq_save(void); /* mask IRQs, returning the state for irq_restore */
void irq_restore(uint32_t cpsr);
bool in_irq(void); /* true inside an interrupt handler */
/* The last interrupt taken, a GPIO one as IRQ_LAST_GPIO + its pin, a
 * wake by the MPM as IRQ_LAST_MPM + the lowest pin it saw. */
#define IRQ_LAST_GPIO 0x1000u
#define IRQ_LAST_MPM  0x2000u
extern volatile unsigned irq_last;
extern const uint32_t *irq_frame;
void timer_init(void);
void timer_resume(void);
uint32_t time_ms(void);
uint32_t time_us(void);
uint64_t timer_count(void);
uint32_t timer_hz(void);

static inline uint32_t time_s(void)
{
	return (uint32_t)(timer_count() / timer_hz());
}

uint32_t timer_ticks(void);
void timer_set_period(uint32_t ms);
void timer_next(uint32_t ms);
/* Called from each tick's interrupt, NULL for none. */
void timer_set_hook(void (*fn)(void));
void delay_us(uint32_t us);

/* What is left of `ms` from `since`, at least 1: a deadline due now
 * still needs a pass. */
static inline uint32_t ms_left(uint32_t since_t, uint32_t duration_ms, uint32_t now)
{
	uint32_t gone = now - since_t;
	return gone >= duration_ms ? 1 : duration_ms - gone;
}

void delay_ms(uint32_t ms);
/* For waits longer than the watchdog allows without a feed. */
void delay_ms_fed(uint32_t duration_ms);
void wdt_arm(uint32_t bark_ms, uint32_t bite_ms, void (*bark)(void));
void wdt_bark_handler(void);
void wdt_stop(void);
void wdt_feed(void);
uint8_t pmic_read(uint32_t addr);
void pmic_write(uint32_t addr, uint8_t val);
void power_off_arm(void);
bool power_key_is_down(void);
/* Which key that is on a watch with more than one, else NULL. */
const char *power_read_key_name(void);
void power_key_irq_init(void);
/* Whether the key raised an interrupt since the last call, and when. */
bool power_take_key_irq(uint32_t *edge_t) __attribute__((warn_unused_result));
/* The second key. Its interrupt is only on while watched. */
bool power_key2_is_down(void);
void power_key2_watch(bool on);
bool power_take_key2_irq(void) __attribute__((warn_unused_result));
uint32_t rtc_read(void);
void rtc_write(uint32_t secs);
/* False while a clock that does not keep the time itself has not been
 * set since the start. */
bool rtc_is_valid(void);
bool vbus_is_present(void);
void vbus_irq_init(void);
bool vbus_take_irq(void) __attribute__((warn_unused_result));
/* A supply by the number the PMIC gives it. */
int regulator_enable(uint32_t regulator, uint32_t voltage_uv);
int regulator_disable(uint32_t regulator);
/* What main does for the SoC: soc_init before anything else (clocks,
 * MMU, interrupts, timer, watchdog), soc_board_init once the log runs
 * and the watch is known (PMIC, supplies). */
void soc_init(void);
void soc_board_init(void);
void reboot(void) __attribute__((noreturn));
void reboot_fatal(const char *what) __attribute__((noreturn));
void fault_record(const char *kind, uint32_t pc, uint32_t lr, uint32_t sp, const uint32_t *regs);

/* What the reset starts. Only the APQ8026, APQ8009W and SDA429W start a
 * recovery, the others take it for the system. */
enum reboot_target {
	REBOOT_SYSTEM,
	REBOOT_BOOTLOADER,
	REBOOT_RECOVERY,
};
extern enum reboot_target reboot_target;
/* From the name adb gives it; any other is the system. */
void reboot_set_target(const char *name);
/* The reset comes after a fault, which a board may want to stop in
 * fastboot. */
extern bool reboot_for_fault;
void reboot_reason_fastboot(void);
/* Whether a reset the firmware did not do itself stops in the boot chain's
 * memory dump mode; < 0 where the SoC has none. A reboot clears it. */
int soc_dload_mode(bool on);
int soc_ram_boot(const uint8_t *kernel);

/* log (see log.h) */
void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_puts(const char *text);

#define SECS_PER_DAY 86400u

extern const char build_id[];
#endif
