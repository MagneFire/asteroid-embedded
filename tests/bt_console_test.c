/* The Bluetooth console service with the real console. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "../src/bt/gatt_console.c"
#include "bt_gatt_fake.h"

static char output[65536];
static unsigned output_len, longest, sends, results, polls;
static uint8_t last_result;
static unsigned room_per_poll;

static void notified(uint16_t handle, const uint8_t *data, unsigned len)
{
	if (handle == exec_handle) {
		CHECK(len == 1 && !tx_count);
		last_result = data[0];
		results++;
		return;
	}
	CHECK(handle == output_handle && output_len + len < sizeof output);
	memcpy(output + output_len, data, len);
	output_len += len;
	output[output_len] = 0;
	sends++;
	if (len > longest)
		longest = len;
}

void wdt_feed(void)
{
}

void bt_poll(void)
{
	polls++;
	stub_ms += 5;
	if (room_per_poll)
		link_room = room_per_poll;
	bt_console_poll();
}

static void clear(void)
{
	output_len = longest = sends = results = 0;
	output[0] = 0;
}

static void open_link(void)
{
	link_room = UINT32_MAX;
	room_per_poll = 0;
	value_max = BT_GATT_VALUE_MAX;
	secure = true;
	bt_console_set_subscribed(output_handle, true);
	bt_console_set_subscribed(exec_handle, true);
	clear();
}

static void pass(void)
{
	console_poll();
	bt_console_poll();
}

static int type(const char *text)
{
	return host_write(CHR_INPUT, text, (unsigned)strlen(text));
}

static int exec(const char *text)
{
	return host_write(CHR_EXEC, text, (unsigned)strlen(text));
}

static void test_security(void)
{
	check_flags();
	CHECK(find_chr(CHR_INPUT) && find_chr(CHR_OUTPUT) && find_chr(CHR_EXEC));
	CHECK(type("echo a\r") == BLE_ATT_ERR_CCCD_IMPORER_CONF);
	CHECK(exec("echo a") == BLE_ATT_ERR_CCCD_IMPORER_CONF);
	bt_console_set_subscribed(output_handle, true);
	CHECK(exec("echo a") == BLE_ATT_ERR_CCCD_IMPORER_CONF);
	open_link();
	secure = false;
	CHECK(type("echo a\r") == BLE_ATT_ERR_INSUFFICIENT_AUTHEN);
	CHECK(exec("echo a") == BLE_ATT_ERR_INSUFFICIENT_AUTHEN);
	pass();
	CHECK(!bt_console_is_active() && !bt_console_is_busy() && !output_len);

	secure = true;
	CHECK(exec("echo a") == 0);
	secure = false;
	for (unsigned i = 0; i < 4; i++)
		pass();
	CHECK(!output_len && !results && !bt_console_is_active());
	bt_console_disconnected();
}

static void test_terminal(void)
{
	open_link();
	pass();
	CHECK(!output_len && !bt_console_is_active());

	unsigned before = activity;
	CHECK(type("echo hi\r") == 0 && activity > before);
	CHECK(!output_len && !console_is_busy() && bt_console_is_busy());
	bt_console_poll();
	CHECK(!strcmp(output, "> echo hi\r\n") && console_is_busy());
	pass();
	CHECK(!strcmp(output, "> echo hi\r\nhi\r\n> "));
	CHECK(bt_console_is_active() && !bt_console_is_busy());

	char many[200];
	memset(many, 'x', sizeof many);
	clear();
	link_room = 0;
	CHECK(host_write(CHR_INPUT, many, 100) == 0);
	CHECK(host_write(CHR_INPUT, many, 200) == BLE_ATT_ERR_INSUFFICIENT_RES);
	pass();
	CHECK(!rx_len && tx_count == 100 && !output_len);
	link_room = UINT32_MAX;
	pass();
	CHECK(output_len == 100 && sends == 1);
	type("\x03");
	pass();
	bt_console_disconnected();
}

static void test_flood(void)
{
	open_link();
	char lines[RX_SIZE];
	memset(lines, '\r', sizeof lines);
	link_room = 0;
	CHECK(host_write(CHR_INPUT, lines, sizeof lines) == 0);
	bt_console_poll();
	CHECK(rx_len && TX_SIZE - tx_count < TX_SIZE && !blocked);
	link_room = UINT32_MAX;
	for (unsigned i = 0; i < 20; i++)
		pass();
	CHECK(!rx_len && !tx_count);
	unsigned newlines = 0;
	for (unsigned i = 0; i < output_len; i++)
		newlines += output[i] == '\n';
	CHECK(newlines >= sizeof lines);
	bt_console_disconnected();
}

static char expected[65536];
static unsigned expected_len;

static void collect(const char *text, size_t len, void *ctx)
{
	memcpy(expected + expected_len, text, len);
	expected_len += (unsigned)len;
}

static void test_long_output(void)
{
	expected_len = 0;
	CHECK(console_exec("mem 0 1024", collect, NULL, expected, NULL));
	console_poll();
	CHECK(expected_len > 2 * TX_SIZE);

	static const unsigned sizes[] = { BT_GATT_VALUE_MAX, 20 };
	for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
		open_link();
		value_max = sizes[i];
		link_room = 0;
		room_per_poll = 3;
		CHECK(exec("mem 0 1024") == 0);
		bt_console_poll();
		console_poll();
		CHECK(polls && !results);
		for (unsigned k = 0; k < 200 && !results; k++)
			bt_poll();
		CHECK(output_len == expected_len && !memcmp(output, expected, expected_len));
		CHECK(longest == sizes[i] && results == 1 && last_result == EXEC_DONE);
		bt_console_disconnected();
	}
}

static void test_stall(void)
{
	open_link();
	link_room = 0;
	CHECK(exec("mem 0 1024") == 0);
	bt_console_poll();
	uint32_t start_t = stub_ms;
	console_poll();
	CHECK(blocked && stub_ms - start_t > DRAIN_MS && stub_ms - start_t < 2 * DRAIN_MS);
	link_room = UINT32_MAX;
	for (unsigned i = 0; i < 10; i++)
		pass();
	CHECK(results == 1 && !blocked && output_len >= TX_SIZE);
	bt_console_disconnected();
}

static void test_exec(void)
{
	open_link();
	CHECK(exec("echo one") == 0);
	CHECK(exec("echo two") == BLE_ATT_ERR_PROC_IN_PROGRESS);
	CHECK(bt_console_is_active() && bt_console_is_busy());
	for (unsigned i = 0; i < 3; i++)
		pass();
	CHECK(!strcmp(output, "one\n") && results == 1 && last_result == EXEC_DONE);
	CHECK(!bt_console_is_active() && !bt_console_is_busy());

	clear();
	link_room = 1;
	CHECK(exec("echo three") == 0);
	for (unsigned i = 0; i < 3; i++)
		pass();
	CHECK(!strcmp(output, "three\n") && !results);
	link_room = 1;
	pass();
	CHECK(results == 1);

	open_link();
	CHECK(console_exec("echo usb", collect, NULL, expected, NULL));
	CHECK(exec("echo four") == 0);
	bt_console_poll();
	CHECK(results == 1 && last_result == EXEC_REFUSED && !output_len);
	console_poll();

	char line[LINE_SIZE + 1];
	memset(line, 'a', sizeof line);
	CHECK(host_write(CHR_EXEC, line, LINE_SIZE) == BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN);
	CHECK(host_write(CHR_EXEC, line, LINE_SIZE - 1) == 0);
	bt_console_disconnected();
}

static void test_disconnect(void)
{
	open_link();
	CHECK(type("bright 77\r") == 0);
	bt_console_poll();
	CHECK(console_is_busy());
	bt_console_disconnected();
	stub_brightness = 5;
	console_poll();
	CHECK(stub_brightness == 5 && !console_is_busy());

	open_link();
	CHECK(exec("bright 77") == 0);
	bt_console_poll();
	bt_console_disconnected();
	console_poll();
	CHECK(stub_brightness == 5 && !console_is_busy());

	open_link();
	link_room = 0;
	CHECK(type("echo ol") == 0);
	pass();
	CHECK(type("d") == 0);
	bt_console_disconnected();
	CHECK(!bt_console_is_active() && !bt_console_is_busy());
	CHECK(type("x") == BLE_ATT_ERR_CCCD_IMPORER_CONF);
	open_link();
	pass();
	CHECK(!output_len);
	CHECK(type("echo new\r") == 0);
	for (unsigned i = 0; i < 3; i++)
		pass();
	CHECK(!strcmp(output, "> echo new\r\nnew\r\n> "));

	bt_console_set_subscribed(output_handle, false);
	CHECK(!bt_console_is_active());

	open_link();
	type("\r");
	pass();
	pass();
	expected_len = 0;
	console_attach(collect, NULL, expected, true);
	bt_console_disconnected();
	expected_len = 0;
	console_input("echo usb\r", 9);
	console_poll();
	CHECK(expected_len == strlen("echo usb\r\nusb\r\n> "));
	console_detach(collect, expected);
}

int main(void)
{
	console_init();
	CHECK(bt_console_init() == 0);
	test_security();
	test_terminal();
	test_flood();
	test_long_output();
	test_stall();
	test_exec();
	test_disconnect();
	if (stub_failures)
		return 1;
	puts("bt_console_test: ok");
	return 0;
}
