/* NimBLE on the UART transport against a controller faked at the UART. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "host/ble_hs.h"
#include "actions.h"
#include "bt/bt.h"
#include "events.h"
#include "log.h"
#include "check.h"

#define HANDLE     0x40
#define LE_META    0x3e
#define DISCONNECT 0x0406

static const struct board test_board = { .name = "test" };
const struct board *board = &test_board;

const ble_uuid128_t bt_asteroid_adv_uuid = BLE_UUID128_INIT(0);

static uint32_t now = 1000;
static uint8_t incoming[65536];
static char disconnection[256];
static unsigned incoming_len, incoming_pos;
static bool controller_answers = true;
static unsigned restarts, disconnects, acl_sent;

uint32_t time_ms(void)
{
	return now;
}

void wdt_feed(void)
{
	now++;
}

void action_bluetooth_restart(void)
{
	restarts++;
}

void reboot(void)
{
	printf("reboot\n");
	exit(1);
}

void log_record(const char *text)
{
	printf("%s\n", text);
}

void log_printf(const char *fmt, ...)
{
	va_list args;
	char line[256];
	va_start(args, fmt);
	vsnprintf(line, sizeof line, fmt, args);
	va_end(args);
	if (strstr(line, "disconnection complete"))
		strcpy(disconnection, line);
}

void events_note(const char *what)
{
}

bool cpu_clock_is_slow(void)
{
	return false;
}

void cpu_clock_set_mode(enum cpu_clock_mode mode)
{
}

void bt_lpm_poll(void)
{
}

void bt_tx_activity(void)
{
}

bool bt_link_byte(uint8_t byte)
{
	return false;
}

static int access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	return 0;
}

/* NimBLE's list of free client configurations needs room for a 64-bit
 * pointer in each, which takes two characteristics that notify. */
int bt_gatt_init(void)
{
	static const ble_uuid16_t service = BLE_UUID16_INIT(0xff00);
	static const ble_uuid16_t first = BLE_UUID16_INIT(0xff01), second = BLE_UUID16_INIT(0xff02);
	static const struct ble_gatt_chr_def characteristics[] = {
		{ .uuid = &first.u, .access_cb = access, .flags = BLE_GATT_CHR_F_NOTIFY },
		{ .uuid = &second.u, .access_cb = access, .flags = BLE_GATT_CHR_F_NOTIFY },
		{ 0 },
	};
	static const struct ble_gatt_svc_def services[] = {
		{ .type = BLE_GATT_SVC_TYPE_PRIMARY,
		  .uuid = &service.u,
		  .characteristics = characteristics },
		{ 0 },
	};
	int ret = ble_gatts_count_cfg(services);
	return ret ? ret : ble_gatts_add_svcs(services);
}

void bt_gatt_battery_check(void)
{
}

void bt_gatt_subscribe(uint16_t conn, uint16_t attr, bool enabled)
{
}

void bt_gatt_disconnected(void)
{
}

void bt_gatt_poll(void)
{
}

bool bt_gatt_is_screenshot_busy(void)
{
	return false;
}

bool bt_gatt_is_active(void)
{
	return false;
}

uint32_t bt_gatt_get_next_ms(void)
{
	return UINT32_MAX;
}

void bt_store_init(void)
{
}

bool bt_store_resolve(const uint8_t rpa[6], uint8_t *type, uint8_t addr[6])
{
	return false;
}

const char *bt_get_kv_name(void)
{
	return "none";
}

void uart_get_stats(unsigned uart, struct uart_stats *stats)
{
	memset(stats, 0, sizeof *stats);
}

unsigned uart_read(unsigned uart, uint8_t *buf, unsigned len)
{
	unsigned left = incoming_len - incoming_pos;
	if (len > left)
		len = left;
	memcpy(buf, incoming + incoming_pos, len);
	incoming_pos += len;
	if (incoming_pos == incoming_len)
		incoming_pos = incoming_len = 0;
	return len;
}

static void receive(uint8_t type, const void *packet, unsigned len)
{
	CHECK(incoming_len + 1 + len <= sizeof incoming);
	incoming[incoming_len++] = type;
	memcpy(incoming + incoming_len, packet, len);
	incoming_len += len;
}

static unsigned reply_len(uint16_t opcode)
{
	switch (opcode) {
	case 0x1001: /* local version */
	case 0x1003: /* features */
	case 0x2003: /* LE features */
	case 0x2018: /* random number */
		return 8;
	case 0x1002: /* supported commands */
		return 64;
	case 0x1009: /* address */
		return 6;
	case 0x2002: /* LE buffer size */
		return 3;
	case 0x2007: /* advertising power */
		return 1;
	default:
		return 0;
	}
}

static void answer(uint16_t opcode)
{
	uint8_t event[6 + 64] = { HCI_EV_COMMAND_COMPLETE, 0, 1, (uint8_t)opcode, opcode >> 8, 0 };
	unsigned len = reply_len(opcode);
	/* Disconnect and the reading of the peer's features end in an event. */
	if (opcode == DISCONNECT || opcode == 0x2016) {
		const uint8_t status[] = { HCI_EV_COMMAND_STATUS, 4,          0, 1,
					   (uint8_t)opcode,       opcode >> 8 };
		receive(HCI_EVENT, status, sizeof status);
		return;
	}
	event[1] = (uint8_t)(4 + len);
	if (opcode == 0x1001)
		event[6] = 8;
	if (opcode == 0x1003)
		event[6 + 4] = 0x60;
	if (opcode == 0x1009)
		event[6] = 1;
	if (opcode == 0x2002) {
		event[6] = 251;
		event[8] = 8;
	}
	receive(HCI_EVENT, event, 6 + len);
}

int uart_write(unsigned uart, const uint8_t *data, unsigned len)
{
	acl_sent += data[0] == HCI_ACL;
	if (data[0] != HCI_COMMAND)
		return 0;
	uint16_t opcode = (uint16_t)(data[1] | data[2] << 8);
	disconnects += opcode == DISCONNECT;
	if (controller_answers)
		answer(opcode);
	return 0;
}

static void run(uint32_t duration_ms)
{
	for (uint32_t start_t = now; now - start_t < duration_ms; now += 10)
		bt_poll();
}

static enum bt_host_state get_state(void)
{
	struct bt_status status;
	bt_host_get_status(&status);
	return status.state;
}

static void start(void)
{
	incoming_len = incoming_pos = 0;
	controller_answers = true;
	restarts = disconnects = acl_sent = 0;
	CHECK(!bt_host_start());
	run(100);
	CHECK(get_state() == BT_HOST_ADVERTISING);
}

/* A controller that says nothing: the host never syncs. */
static void silent_controller(void)
{
	incoming_len = incoming_pos = 0;
	controller_answers = false;
	restarts = 0;
	CHECK(!bt_host_start());
	run(12000);
	CHECK(restarts == 1 && get_state() == BT_HOST_FAILED && !bt_host_is_running());
}

static void connect_peer(void)
{
	/* As a peripheral, at 30 ms with a timeout of 5 s. */
	const uint8_t event[] = { LE_META, 19, 1, 0,  HANDLE, 0, 1, 0,    1, 2, 3,
				  4,       5,  6, 24, 0,      0, 0, 0xf4, 1, 0 };
	start();
	receive(HCI_EVENT, event, sizeof event);
	run(100);
	CHECK(get_state() == BT_HOST_CONNECTED);
}

static void disconnected(uint8_t status)
{
	const uint8_t event[] = { 5, 4, status, HANDLE, 0, 0x16 };
	receive(HCI_EVENT, event, sizeof event);
	run(100);
}

static void failed_disconnect(void)
{
	connect_peer();
	bt_host_disconnect();
	disconnected(0);
	CHECK(disconnects == 1 && !restarts && get_state() == BT_HOST_ADVERTISING);
	bt_host_stop();

	connect_peer();
	bt_host_disconnect();
	disconnected(0x1f);
	CHECK(disconnects == 1 && restarts == 1);
	CHECK(!strcmp(disconnection,
		      "bt: disconnection complete, status 1f, handle 64, reason 16\n"));
	bt_host_stop();
}

static void completed(uint8_t packets)
{
	const uint8_t event[] = { 0x13, 5, 1, HANDLE, 0, packets, 0 };
	receive(HCI_EVENT, event, sizeof event);
}

static void connect_and_send(void)
{
	connect_peer();
	for (unsigned i = 0; i < 2; i++)
		CHECK(!ble_gatts_notify_custom(HANDLE, 1, ble_hs_mbuf_from_flat("test", 4)));
	CHECK(acl_sent > 1);
}

/* The supervision timeout is 5 s, so 7 s without progress is too long,
 * and the polls after that take 500 ms. */
static void stalled_link(void)
{
	connect_and_send();
	run(6000);
	CHECK(!restarts && bt_get_idle_ms() <= 1000);
	completed(1);
	run(6500);
	CHECK(!restarts);
	run(700);
	CHECK(!restarts && bt_get_idle_ms() <= 100);
	run(500);
	CHECK(restarts == 1);
	run(20000);
	CHECK(restarts == 1);
	bt_host_stop();

	connect_peer();
	completed((uint8_t)acl_sent);
	run(20000);
	CHECK(!restarts);
	disconnected(0);
	run(20000);
	CHECK(!restarts);
	bt_host_stop();
}

/* The main loop is blocked for longer than the limit, and the chip only
 * gets to report its packets after the first poll. */
static void blocked_main_loop(void)
{
	connect_and_send();
	now += 20000;
	bt_poll();
	CHECK(!restarts);
	completed((uint8_t)acl_sent);
	run(20000);
	CHECK(!restarts);
	bt_host_stop();

	connect_and_send();
	now += 20000;
	bt_poll();
	/* Blocked again before the chip gets to it. */
	now += 20000;
	bt_poll();
	CHECK(!restarts);
	completed(1);
	run(6000);
	CHECK(!restarts);
	bt_host_stop();

	connect_and_send();
	now += 20000;
	run(400);
	CHECK(!restarts);
	run(200);
	CHECK(restarts == 1);
	bt_host_stop();
}

static struct bt_transport_stats get_stats(void)
{
	struct bt_transport_stats stats;
	bt_transport_get_stats(&stats);
	return stats;
}

/* A write command to an attribute that is not there, which is ignored. */
static void write_command(void)
{
	const uint8_t packet[] = { HANDLE, 0x20, 8, 0, 4, 0, 4, 0, 0x52, 0xff, 0xff, 0 };
	receive(HCI_ACL, packet, sizeof packet);
}

static void burst(void)
{
	connect_peer();
	completed((uint8_t)acl_sent);
	run(10);
	struct bt_transport_stats before = get_stats();
	for (unsigned i = 0; i < 200; i++)
		write_command();
	bt_poll();
	struct bt_transport_stats after = get_stats();
	CHECK(!incoming_len);
	CHECK(after.acl_in - before.acl_in == 200 && after.dropped == before.dropped);

	for (unsigned i = 0; i < 100; i++)
		completed(0);
	bt_poll();
	after = get_stats();
	CHECK(after.events - before.events == 100 && after.dropped == before.dropped);

	for (unsigned i = 0; i < 40; i++)
		write_command();
	uint32_t start_t = now;
	bt_host_disconnect();
	CHECK(disconnects == 1 && now - start_t < 100 && !incoming_len);
	disconnected(0);
	CHECK(get_state() == BT_HOST_ADVERTISING && get_stats().dropped == before.dropped);
	CHECK(!restarts);
	bt_host_stop();
}

int main(void)
{
	start();
	bt_host_stop();
	silent_controller();
	failed_disconnect();
	stalled_link();
	blocked_main_loop();
	burst();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
