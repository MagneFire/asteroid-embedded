/* The Broadcom sleep handshake: BT_WAKE follows the host's own sending
 * only, HOST_WAKE only keeps the host awake. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "storage/firmware.h"
#include "bt/bt.h"
#include "sched.h"
#include "check.h"

#define DEV_WAKE  10
#define HOST_WAKE 11

static struct board test_board;
const struct board *board = &test_board;

static uint32_t now;
static unsigned pins[256];
static bool uart_quiet = true;
static unsigned irq_pin, irq_type;
static void (*irq_fn)(unsigned pin);
static const uint8_t hcd[] = { 0x4e, 0xfc, 0 };

uint32_t time_ms(void)
{
	return now;
}

void wdt_feed(void)
{
	now++;
}

unsigned gpio_get(unsigned pin)
{
	return pins[pin];
}

void gpio_set(unsigned pin, unsigned value)
{
	pins[pin] = value;
}

void gpio_irq_config(unsigned pin, unsigned type, void (*handler)(unsigned pin))
{
	irq_pin = pin;
	irq_type = type;
	irq_fn = handler;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	return 0;
}

int regulator_disable(uint32_t regulator)
{
	return 0;
}

const void *firmware_get(const char *name, uint32_t *size)
{
	*size = sizeof hcd;
	return hcd;
}

int uart_init(unsigned uart, unsigned first_gpio, unsigned func, uint32_t baud, bool flow)
{
	return 0;
}

int uart_set_baud(unsigned uart, uint32_t baud)
{
	return 0;
}

unsigned uart_read(unsigned uart, uint8_t *buf, unsigned len)
{
	return 0;
}

void uart_hold_rfr(unsigned uart, bool hold)
{
}

bool uart_is_cts_active(unsigned uart)
{
	return true;
}

void uart_stop(unsigned uart)
{
}

bool uart_is_idle(unsigned uart)
{
	return uart_quiet;
}

void uart_hold_rx(unsigned uart, bool hold)
{
}

void uart_stats(unsigned uart, uint32_t *rx, uint32_t *tx, uint32_t *errors)
{
	*rx = *tx = *errors = 0;
}

void hci_reset_parser(void)
{
}

void hci_set_handler(hci_packet_fn handler)
{
}

int hci_cmd(uint16_t opcode, const void *param, uint8_t plen, uint8_t *rsp, unsigned *rsp_len,
	    uint32_t timeout_ms)
{
	if (rsp && rsp_len)
		memset(rsp, 0, *rsp_len);
	return 0;
}

void hci_stats(uint32_t *packets, uint32_t *errors)
{
	*packets = *errors = 0;
}

unsigned hci_get_bad_bytes(char *out, unsigned size)
{
	out[0] = 0;
	return 0;
}

bool hci_link_is_attached(void)
{
	return false;
}

bool hci_link_is_idle(void)
{
	return true;
}

/* Each edge leaves an event for the masked check before the core idles. */
static void host_wake(bool asserted, bool active)
{
	pins[HOST_WAKE] = asserted == active;
	CHECK(!sched_has_pending());
	irq_fn(HOST_WAKE);
	CHECK(sched_has_pending());
	sched_run(now);
	CHECK(!sched_has_pending());
}

static void handshake(bool dev_active, bool host_active)
{
	test_board.bt.patch = "test.hcd";
	test_board.bt.dev_wake = DEV_WAKE;
	test_board.bt.host_wake = HOST_WAKE;
	test_board.bt.dev_wake_active = dev_active;
	test_board.bt.host_wake_active = host_active;
	pins[HOST_WAKE] = !host_active;
	uart_quiet = true;
	struct bt_info info;
	CHECK(!bt_start(NULL, &info));
	CHECK(irq_pin == HOST_WAKE && irq_type == GPIO_IRQ_EDGE_BOTH && irq_fn);
	CHECK(pins[DEV_WAKE] == dev_active);
	CHECK(!bt_can_power_collapse());

	/* The chip has data while the host has nothing to send: BT_WAKE
	 * still drops a second after the last sending, and no timer runs
	 * while HOST_WAKE is held. */
	host_wake(true, host_active);
	CHECK(pins[DEV_WAKE] == dev_active);
	now += 999;
	bt_lpm_poll();
	CHECK(pins[DEV_WAKE] == dev_active);
	CHECK(bt_lpm_get_next_ms() == 1);
	now++;
	bt_lpm_poll();
	CHECK(pins[DEV_WAKE] != dev_active);
	CHECK(bt_lpm_get_next_ms() == UINT32_MAX);
	CHECK(!bt_can_power_collapse());
	now += 5000;
	bt_lpm_poll();
	CHECK(pins[DEV_WAKE] != dev_active);
	CHECK(!bt_can_power_collapse());

	/* Its release lets the host sleep. */
	host_wake(false, host_active);
	bt_lpm_poll();
	CHECK(bt_can_power_collapse());
	CHECK(bt_lpm_get_next_ms() == UINT32_MAX);

	/* A new edge alone does not raise BT_WAKE. */
	host_wake(true, host_active);
	bt_lpm_poll();
	CHECK(pins[DEV_WAKE] != dev_active);
	host_wake(false, host_active);

	/* Sending raises it, and it waits for the UART to be idle. */
	bt_tx_activity();
	CHECK(pins[DEV_WAKE] == dev_active);
	CHECK(!bt_can_power_collapse());
	CHECK(bt_lpm_get_next_ms() == 1000);
	uart_quiet = false;
	now += 1500;
	bt_lpm_poll();
	CHECK(pins[DEV_WAKE] == dev_active);
	CHECK(bt_lpm_get_next_ms() == 1);
	CHECK(!bt_can_power_collapse());
	uart_quiet = true;
	bt_lpm_poll();
	CHECK(pins[DEV_WAKE] != dev_active);
	CHECK(bt_can_power_collapse());

	bt_stop();
	CHECK(bt_can_power_collapse());
	CHECK(bt_lpm_get_next_ms() == UINT32_MAX);
}

static unsigned driver_calls;

static int driver_start(const uint8_t *bdaddr, struct bt_info *info)
{
	driver_calls++;
	return 0;
}

static void driver_action(void)
{
	driver_calls++;
}

static bool driver_predicate(void)
{
	driver_calls++;
	return true;
}

static bool driver_link_byte(uint8_t byte)
{
	return byte == 0xfd;
}

static uint32_t driver_next_ms(void)
{
	return 7;
}

/* A chip with its own driver: none of it touches this one's lines. */
static void own_driver(void)
{
	static const struct bt_driver driver = {
		.start = driver_start,
		.stop = driver_action,
		.is_running = driver_predicate,
		.tx_activity = driver_action,
		.link_byte = driver_link_byte,
		.lpm_poll = driver_action,
		.lpm_get_next_ms = driver_next_ms,
		.can_power_collapse = driver_predicate,
	};
	test_board.bt.driver = &driver;
	unsigned dev_wake = pins[DEV_WAKE];
	struct bt_info info;
	CHECK(bt_is_present() && !bt_start(NULL, &info) && bt_is_running());
	bt_tx_activity();
	bt_lpm_poll();
	CHECK(bt_can_power_collapse() && bt_lpm_get_next_ms() == 7);
	CHECK(bt_link_byte(0xfd) && !bt_link_byte(0x04));
	bt_stop();
	CHECK(driver_calls == 6 && pins[DEV_WAKE] == dev_wake);
	test_board.bt.driver = NULL;
	CHECK(!bt_is_running() && !bt_link_byte(0xfd));
}

int main(void)
{
	handshake(true, true);
	handshake(false, false);
	handshake(true, false);
	own_driver();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
