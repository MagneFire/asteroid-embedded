#ifndef ASTEROID_H
#define ASTEROID_H
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
typedef void (*say_fn)(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#include "soc.h"
#include "board/board.h"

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
void irq_attach(unsigned id, void (*fn)(void));
void irq_set_edge(unsigned id);
void irq_detach(unsigned id);
void irq_mask(unsigned id);
void irq_unmask(unsigned id);
#define GPIO_INPUT     0
#define GPIO_OUTPUT    1
#define GPIO_PULL_NONE 0
#define GPIO_PULL_DOWN 1
#define GPIO_PULL_UP   3
void gpio_config(unsigned gpio, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma);
unsigned gpio_get(unsigned gpio);
void gpio_set(unsigned gpio, unsigned value);
/* The pin's configuration as the SoC keeps it, for the console. */
uint32_t gpio_raw_config(unsigned gpio);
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
bool i2c_busy(unsigned bus);
/* How long a slave may hold the clock on a transfer this master has on
 * the bus before it is given up, beyond the usual 20 ms; 0 for none. */
void i2c_set_timeout(unsigned bus, uint32_t stretch_ms);
/* Puts the board's chips_off to sleep; false when it has none. */
bool board_power_off_chips(void);
bool haptics_init(void);
void haptics_play(const uint16_t *on_off_ms, unsigned count);
void haptics_poll(void);
bool haptics_busy(void);
/* A short pulse for a crown step. */
void haptics_play_tick(void);
void haptics_set_ticks(bool enabled);
uint32_t haptics_next_ms(void);
/* Silent while on, as while another processor has the motor's bus. */
void haptics_hold(bool on);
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
bool uart_cts(unsigned uart);
void uart_stop(unsigned uart);
bool uart_idle(unsigned uart);
void uart_hold_rx(unsigned uart, bool hold);
void uart_stats(unsigned uart, uint32_t *rx, uint32_t *tx, uint32_t *errors);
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
static inline uint32_t ms_left(uint32_t since, uint32_t ms, uint32_t now)
{
	uint32_t gone = now - since;
	return gone >= ms ? 1 : ms - gone;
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
const char *power_key_name(void);
void power_key_irq_init(void);
/* Whether the key raised an interrupt since the last call, and when. */
bool power_take_key_irq(uint32_t *edge_ms) __attribute__((warn_unused_result));
/* The second key. Its interrupt is only on while watched. */
bool power_key2_is_down(void);
void power_key2_watch(bool on);
bool power_take_key2_irq(void) __attribute__((warn_unused_result));
uint32_t rtc_read(void);
void rtc_write(uint32_t secs);
/* False while a clock that does not keep the time itself has not been
 * set since the start. */
bool rtc_valid(void);
bool vbus_present(void);
void vbus_irq_init(void);
bool vbus_take_irq(void) __attribute__((warn_unused_result));
/* The watch's battery driver (board->battery_driver). */
void batt_init(void);
void batt_poll(void);
uint32_t batt_next_ms(void);
uint32_t batt_percent(void);
bool batt_charging(void);
bool batt_has_cable(void);
bool batt_is_on_usb(void);
void batt_cable_irq_init(void);
bool batt_take_cable_irq(void) __attribute__((warn_unused_result));
void batt_set_asleep(bool asleep);
uint32_t batt_mv(void);
int32_t batt_ua(void);
int32_t batt_avg_ua(void);
bool batt_has_current_age(void);
uint32_t batt_ua_age_ms(void);
const char *batt_status(void);
/* The watch's light sensor (board->light): light_finish gives the lux
 * since light_start, or -1 without a reading. */
void light_init(void);
void light_start(void);
/* Holds the sensor powered between readings, for reading it often. */
void light_keep(bool on);
int32_t light_finish(void);
/* The console's light command, by default what went into the last
 * reading. */
void light_command(const char *args, say_fn say);
/* The watch's wear sensor (board->wear), apart from the hub. Without
 * one, or before its first reading, wear_on_wrist is the hub's
 * hub_on_wrist: 1 on the wrist, 0 off it, -1 unknown. */
bool wear_init(void);
void wear_poll(void);
/* Called on each pass: off, the sensor stops, the hub's too, and
 * wear_poll is not. */
void wear_set_enabled(bool enabled);
bool wear_present(void);
int wear_on_wrist(void);
uint32_t wear_next_ms(void);
void wear_status(say_fn say);
/* The watch's hands (board->hands), on a watch that has them. */
bool hands_init(void);
void hands_set_time(void);
void hands_aside(bool on);
void hands_status(say_fn say);
void hands_move(uint8_t minute, uint8_t hour, uint8_t opts);
void hands_move_one(uint8_t hand, uint8_t pos, uint8_t opts);
void hands_calibrate(uint8_t hand, bool ccw, uint8_t steps);
/* The watch's crown (board->crown): crown_poll gives the counts turned
 * since the last call, positive one way and negative the other. */
bool crown_init(void);
int32_t crown_poll(void);
void crown_set_asleep(bool asleep);
void crown_stats(uint32_t *irqs, uint32_t *errors);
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
extern bool reboot_to_bootloader;
/* The reset comes after a fault, which a board may want to stop in
 * fastboot. */
extern bool reboot_for_fault;
void reboot_reason_fastboot(void);
/* Whether a reset the firmware did not do itself stops in the boot chain's
 * memory dump mode; < 0 where the SoC has none. A reboot clears it. */
int soc_dload_mode(bool on);

/* log (see log.h) */
void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_puts(const char *text);

#define SECS_PER_DAY 86400u

extern const char build_id[];
#endif
