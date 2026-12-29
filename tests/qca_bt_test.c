/* The WCN3988 driver against a fake chip on a fake UART: its bring-up,
 * the files it is sent and the in-band sleep. With argv naming a real
 * patch and NVM file, those are sent as well. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "bt/bt.h"
#include "bt/qca.h"
#include "lib/bytes.h"
#include "storage/firmware.h"
#include "check.h"

#define REG_ON       47
#define CORE_ON      57
#define WAKE_ACK     0xfc
#define WAKE_IND     0xfd
#define SLEEP_IND    0xfe
#define MAX_RECEIVED (512 * 1024)

static const struct board test_board = {
	.bt = { .driver = &bt_qca,
		.uart = 6,
		.gpio = 20,
		.func = 2,
		.reg_on = REG_ON,
		.core_on = CORE_ON,
		.mpm = 13,
		.smps = 5,
		.smps_uv = 1352000,
		.fw_part = "bluetooth",
		.patch = "patch",
		.nvm = "nvm" },
};
const struct board *board = &test_board;

static const uint8_t address[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };

static uint8_t *patch_file, *nvm_source;
static uint32_t patch_size, nvm_size;

static uint32_t now;

/* The chip. */
static struct {
	bool rail, reg_on, core_on, sleeps, ignores_wake, silent_baud, rejects_segment;
	uint32_t baud;
	uint8_t packet[300];
	unsigned packet_len;
	uint8_t *received;
	uint32_t received_len;
	unsigned silent_segments, answered_segments, resets, wakes, acks, sleep_notes;
	bool host_awake;
	uint8_t bdaddr[6];
} fake;

static uint8_t queue[1024];
static unsigned queue_head, queue_tail;
static uint32_t host_baud;
static bool uart_on, rfr_held;
static enum wake_pin_level wake_level;
static unsigned rail_votes;

static void reply(const uint8_t *data, unsigned len)
{
	for (unsigned i = 0; i < len; i++)
		queue[queue_tail++ % sizeof queue] = data[i];
}

static void reply_vendor(const uint8_t *data, uint8_t len)
{
	const uint8_t header[3] = { HCI_EVENT, 0xff, len };
	reply(header, sizeof header);
	reply(data, len);
}

static void reply_complete(uint16_t opcode, const uint8_t *data, uint8_t len)
{
	const uint8_t header[6] = { HCI_EVENT,          0x0e,
				    (uint8_t)(3 + len), 1,
				    (uint8_t)opcode,    (uint8_t)(opcode >> 8) };
	reply(header, sizeof header);
	reply(data, len);
}

/* The segment that completes a file is always answered, and all of the
 * NVM's are. */
static void take_segment(const uint8_t *data, unsigned len)
{
	CHECK(len && len <= 243 && fake.received_len + len <= MAX_RECEIVED);
	memcpy(fake.received + fake.received_len, data, len);
	fake.received_len += len;
	bool silent = fake.received_len < patch_size && patch_file[14] & 1;
	if (silent) {
		fake.silent_segments++;
		return;
	}
	fake.answered_segments++;
	const uint8_t answer[3] = { 0, 4, fake.rejects_segment };
	const uint8_t status = 0;
	/* A command complete on top does not end the wait. */
	reply_complete(0xfc00, &status, 1);
	reply_vendor(answer, sizeof answer);
}

static void take_nvm_bdaddr(void)
{
	const uint8_t *nvm = fake.received + patch_size;
	uint32_t offset = nvm[0] == 4 ? 8 : 4;
	while (le16(nvm + offset) != 2)
		offset += 12u + le16(nvm + offset + 2);
	memcpy(fake.bdaddr, nvm + offset + 12, 6);
}

static void take_command(void)
{
	uint16_t opcode = le16(fake.packet + 1);
	const uint8_t *param = fake.packet + 4;
	if (opcode == 0xfc00 && param[0] == 0x19) {
		const uint8_t version[14] = { 0, 2, 10, 0, 0, 0, 1, 0, 1, 2, 0x44, 0, 0, 0 };
		reply_vendor(version, sizeof version);
	} else if (opcode == 0xfc00 && param[0] == 0x1e) {
		CHECK(param[1] + 2 == fake.packet[3]);
		take_segment(param + 2, param[1]);
	} else if (opcode == 0xfc48) {
		CHECK(param[0] == 0x0e && rfr_held);
		fake.baud = 3000000;
		const uint8_t answer[3] = { 0, 0x92, 0 };
		if (!fake.silent_baud)
			reply_vendor(answer, sizeof answer);
	} else if (opcode == 0x0c03) {
		const uint8_t status = 0;
		CHECK(fake.received_len == patch_size + nvm_size);
		fake.resets++;
		take_nvm_bdaddr();
		reply_complete(opcode, &status, 1);
		fake.sleeps = true;
	} else if (opcode == 0x1001) {
		const uint8_t version[9] = { 0, 11, 1, 2, 11, 0x1d, 0, 3, 4 };
		reply_complete(opcode, version, sizeof version);
	} else if (opcode == 0x1009) {
		uint8_t answer[7] = { 0 };
		memcpy(answer + 1, fake.bdaddr, 6);
		reply_complete(opcode, answer, sizeof answer);
	} else {
		const uint8_t unknown = 1;
		reply_complete(opcode, &unknown, 1);
	}
}

static void take_byte(uint8_t byte)
{
	if (!fake.packet_len && fake.sleeps && byte >= WAKE_ACK && byte <= SLEEP_IND) {
		const uint8_t ack = WAKE_ACK;
		if (byte == WAKE_ACK)
			fake.acks++;
		fake.wakes += byte == WAKE_IND;
		fake.sleep_notes += byte == SLEEP_IND;
		if (byte == WAKE_IND && !fake.ignores_wake)
			reply(&ack, 1);
		if (byte != WAKE_ACK)
			fake.host_awake = byte == WAKE_IND;
		return;
	}
	/* Nothing may be sent before the wake-up. */
	CHECK(!fake.sleeps || fake.host_awake);
	fake.packet[fake.packet_len++] = byte;
	unsigned need = fake.packet_len < 4 ? 4 : 4u + fake.packet[3];
	if (fake.packet_len == need) {
		CHECK(fake.packet[0] == HCI_COMMAND);
		take_command();
		fake.packet_len = 0;
	}
}

uint32_t time_ms(void)
{
	return now;
}

void wdt_feed(void)
{
	now++;
}

void gpio_set(unsigned gpio, unsigned value)
{
	CHECK(gpio == REG_ON || gpio == CORE_ON);
	/* The chip's supply is there first, and REG_ON before the core. */
	CHECK(!value || (fake.rail && (gpio == REG_ON || fake.reg_on)));
	*(gpio == REG_ON ? &fake.reg_on : &fake.core_on) = value;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	CHECK(pin == 13);
	wake_level = level;
}

int rpm_smps_enable(uint32_t smps, uint32_t voltage_uv, uint32_t load_ma)
{
	CHECK(smps == 5 && voltage_uv == 1352000 && load_ma == 10);
	fake.rail = true;
	rail_votes++;
	return 0;
}

int rpm_smps_disable(uint32_t smps)
{
	CHECK(smps == 5 && !fake.reg_on && !fake.core_on);
	fake.rail = false;
	return 0;
}

int firmware_read_from(const char *part, const char *path, uint32_t off, void *buf, uint32_t len)
{
	CHECK(!strcmp(part, "bluetooth"));
	bool is_patch = !strcmp(path, "patch");
	const uint8_t *file = is_patch ? patch_file : nvm_source;
	uint32_t size = is_patch ? patch_size : nvm_size;
	if (!file)
		return -EIO;
	if (off >= size)
		return 0;
	if (len > size - off)
		len = size - off;
	memcpy(buf, file + off, len);
	return (int)len;
}

int uart_init(unsigned uart, unsigned first_gpio, unsigned func, uint32_t baud, bool flow)
{
	CHECK(uart == 6 && first_gpio == 20 && func == 2 && flow);
	CHECK(fake.reg_on && fake.core_on);
	fake.baud = host_baud = baud;
	uart_on = true;
	return 0;
}

int uart_set_baud(unsigned uart, uint32_t baud)
{
	host_baud = baud;
	return 0;
}

int uart_write(unsigned uart, const uint8_t *data, unsigned len)
{
	CHECK(uart_on && host_baud == fake.baud);
	for (unsigned i = 0; i < len; i++)
		take_byte(data[i]);
	return 0;
}

unsigned uart_read(unsigned uart, uint8_t *buf, unsigned len)
{
	unsigned count = 0;
	if (rfr_held)
		return 0;
	CHECK(queue_head == queue_tail || host_baud == fake.baud);
	while (count < len && queue_head != queue_tail)
		buf[count++] = queue[queue_head++ % sizeof queue];
	return count;
}

void uart_hold_rfr(unsigned uart, bool hold)
{
	rfr_held = hold;
}

bool uart_is_cts_active(unsigned uart)
{
	return true;
}

void uart_stop(unsigned uart)
{
	uart_on = false;
}

bool uart_is_idle(unsigned uart)
{
	return queue_head == queue_tail;
}

void uart_stats(unsigned uart, uint32_t *rx_bytes, uint32_t *tx_bytes, uint32_t *errors)
{
	*rx_bytes = *tx_bytes = *errors = 0;
}

void bt_tx_activity(void)
{
	bt_qca.tx_activity();
}

bool bt_link_byte(uint8_t byte)
{
	return bt_qca.link_byte(byte);
}

static void put_tag(uint8_t **cursor, uint16_t tag, const uint8_t *data, uint16_t len)
{
	uint8_t *tag_start = *cursor;
	memset(tag_start, 0, 12);
	tag_start[0] = (uint8_t)tag;
	tag_start[2] = (uint8_t)len;
	memcpy(tag_start + 12, data, len);
	*cursor += 12 + len;
}

static void put_header(uint8_t *file, uint8_t type, uint32_t len)
{
	file[0] = type;
	file[1] = (uint8_t)len;
	file[2] = (uint8_t)(len >> 8);
	file[3] = (uint8_t)(len >> 16);
}

#define NVM_TAGS (4 * 12 + 6 + 9 + 1 + 40)

/* The tags, in a set of their own or as the first of two. */
static uint32_t make_nvm(uint8_t *file, bool nested)
{
	static const uint8_t uart[9] = { 0x02, 1, 0x11, 8, 4, 0x14, 0x28, 2, 0x15 };
	static const uint8_t old_addr[6] = { 1, 2, 3, 4, 5, 6 }, zero, other[40] = { 0xaa };
	uint8_t *cursor = file + (nested ? 8 : 4);
	put_tag(&cursor, 2, old_addr, 6);
	put_tag(&cursor, 17, uart, 9);
	put_tag(&cursor, 27, &zero, 1);
	put_tag(&cursor, 36, other, 40);
	if (nested) {
		put_header(file + 4, 2, NVM_TAGS);
		put_header(cursor, 3, 60);
		/* Looks like a tag 2 but is not one. */
		memset(cursor + 4, 2, 60);
		cursor += 64;
	}
	put_header(file, nested ? 4 : 2, (uint32_t)(cursor - file) - 4);
	return (uint32_t)(cursor - file);
}

static void test_patch_header(void)
{
	uint8_t header[QCA_PATCH_HEADER] = { 1, 0x30, 0x5b, 3 };
	struct qca_patch patch;
	header[14] = 3;
	header[16] = 0x0a;
	header[18] = 1;
	header[19] = 2;
	header[20] = 2;
	CHECK(!qca_patch_parse(header, &patch));
	CHECK(patch.size == 219956 && patch.download_mode == 3 && patch.product == 0x0a &&
	      patch.rom_build == 0x0201 && patch.version == 2);
	header[14] = 4;
	CHECK(qca_patch_parse(header, &patch) == -EINVAL);
	header[14] = 3;
	header[0] = 2;
	CHECK(qca_patch_parse(header, &patch) == -EINVAL);
	header[0] = 1;
	put_header(header, 1, QCA_PATCH_HEADER - 4);
	CHECK(qca_patch_parse(header, &patch) == -EINVAL);
}

static void test_nvm(bool nested)
{
	uint8_t before[256], file[256];
	uint32_t size = make_nvm(before, nested), first = nested ? 8 : 4;
	uint32_t uart = first + 12 + 6 + 12, sleep = uart + 9 + 12;
	memcpy(file, before, size);
	CHECK(!qca_nvm_set_params(file, size, address));
	for (unsigned i = 0; i < 6; i++)
		CHECK(file[first + 12 + i] == address[5 - i]);
	CHECK(file[uart] == 0x82 && file[uart + 2] == 0x0e && file[sleep] == 1);
	/* Nothing else changes. */
	memcpy(before + first + 12, file + first + 12, 6);
	before[uart] = 0x82;
	before[uart + 2] = 0x0e;
	before[sleep] = 1;
	CHECK(!memcmp(before, file, size));

	make_nvm(file, nested);
	CHECK(!qca_nvm_set_params(file, size, NULL) && file[first + 12] == 1);

	/* Every truncation, and lengths that run out of the set. */
	for (uint32_t cut = 0; cut < size; cut++) {
		uint8_t *exact = malloc(cut ? cut : 1);
		make_nvm(file, nested);
		memcpy(exact, file, cut);
		CHECK(qca_nvm_set_params(exact, cut, address) == -EINVAL);
		if (cut >= 4) {
			put_header(exact, exact[0], cut - 4);
			(void)!qca_nvm_set_params(exact, cut, address);
		}
		free(exact);
	}
	make_nvm(file, nested);
	file[first + 2] = 0xff;
	CHECK(qca_nvm_set_params(file, size, address) == -EINVAL);
	make_nvm(file, nested);
	file[first + 2] = 5;
	CHECK(qca_nvm_set_params(file, size, address) == -EINVAL);
	make_nvm(file, nested);
	file[uart - 12] = 99;
	CHECK(qca_nvm_set_params(file, size, address) == -EINVAL);
	make_nvm(file, nested);
	file[first] = 99;
	CHECK(qca_nvm_set_params(file, size, address) == -EINVAL);
	file[0] = 3;
	CHECK(qca_nvm_set_params(file, size, address) == -EINVAL);
	if (nested) {
		make_nvm(file, nested);
		put_header(file + 4, 2, size - 7);
		CHECK(qca_nvm_set_params(file, size, address) == -EINVAL);
	}
}

static void reset_fake(void)
{
	uint8_t *received = fake.received;
	memset(&fake, 0, sizeof fake);
	fake.received = received;
	queue_head = queue_tail = 0;
	wake_level = WAKE_PIN_OFF;
}

static void check_off(void)
{
	CHECK(!bt_qca.is_running() && !uart_on && !rfr_held && !fake.rail && !fake.reg_on &&
	      !fake.core_on && wake_level == WAKE_PIN_OFF && bt_qca.can_power_collapse() &&
	      bt_qca.lpm_get_next_ms() == UINT32_MAX);
}

static void test_start(uint8_t mode)
{
	struct bt_info info;
	reset_fake();
	patch_file[14] = mode;
	CHECK(!bt_qca.start(address, &info));
	CHECK(bt_qca.is_running() && wake_level == WAKE_PIN_LOW && host_baud == 3000000);
	CHECK(!memcmp(info.bdaddr, address, 6) && info.lmp_subversion == 0x0403 && !info.failed);
	CHECK(fake.resets == 1 && !memcmp(fake.received, patch_file, patch_size));
	uint8_t *want = malloc(nvm_size);
	memcpy(want, nvm_source, nvm_size);
	CHECK(!qca_nvm_set_params(want, nvm_size, address));
	CHECK(!memcmp(fake.received + patch_size, want, nvm_size));
	free(want);
	unsigned patch_segments = (patch_size + 242) / 243, nvm_segments = (nvm_size + 242) / 243;
	CHECK(fake.silent_segments == (mode & 1 ? patch_segments - 1 : 0));
	CHECK(fake.silent_segments + fake.answered_segments == patch_segments + nvm_segments);
	bt_qca.stop();
	check_off();
}

static void check_start_fails(const char *step)
{
	struct bt_info info;
	CHECK(bt_qca.start(address, &info) != 0);
	CHECK(info.failed && !strcmp(info.failed, step));
	check_off();
}

static void test_failures(void)
{
	struct bt_info info;
	reset_fake();
	fake.silent_baud = true;
	CHECK(!bt_qca.start(address, &info));
	bt_qca.stop();

	reset_fake();
	fake.rejects_segment = true;
	check_start_fails("patch download");

	reset_fake();
	unsigned votes = rail_votes;
	uint8_t *file = patch_file;
	patch_file = NULL;
	check_start_fails("patch file");
	patch_file = file;
	nvm_source[0] ^= 1;
	check_start_fails("nvm settings");
	nvm_source[0] ^= 1;
	CHECK(rail_votes == votes);

	patch_size--;
	check_start_fails("patch download");
	patch_size++;
}

static void send_from_chip(uint8_t byte)
{
	reply(&byte, 1);
	hci_poll();
}

static void send_host_command(void)
{
	static const uint8_t command[] = { 0x03, 0x0c, 0 };
	fake.received_len = patch_size + nvm_size;
	CHECK(!hci_send(HCI_COMMAND, command, sizeof command));
	hci_poll();
}

static void test_sleep(void)
{
	struct bt_info info;
	reset_fake();
	CHECK(!bt_qca.start(address, &info));
	/* The first command after the reset woke the chip. */
	CHECK(fake.wakes == 1 && fake.host_awake);
	CHECK(!bt_qca.can_power_collapse());
	uint32_t next_ms = bt_qca.lpm_get_next_ms();
	CHECK(next_ms && next_ms <= 1000);
	now += next_ms - 1;
	bt_qca.lpm_poll();
	CHECK(!fake.sleep_notes && bt_qca.lpm_get_next_ms() == 1);
	now++;
	bt_qca.lpm_poll();
	CHECK(fake.sleep_notes == 1 && bt_qca.lpm_get_next_ms() == UINT32_MAX);
	CHECK(bt_qca.can_power_collapse());

	/* The chip's direction is its own: acknowledged, and nothing that
	 * wakes ours. A repeated wake-up is acknowledged again. */
	send_from_chip(WAKE_IND);
	CHECK(fake.acks == 1 && fake.wakes == 1 && !bt_qca.can_power_collapse());
	send_from_chip(WAKE_IND);
	CHECK(fake.acks == 2);
	send_from_chip(SLEEP_IND);
	CHECK(fake.acks == 2 && bt_qca.can_power_collapse());

	/* Sending wakes the chip once, and again after the next sleep. */
	send_host_command();
	send_host_command();
	CHECK(fake.wakes == 2 && fake.resets == 3);
	now += 1000;
	bt_qca.lpm_poll();
	CHECK(fake.sleep_notes == 2);

	/* Unread input holds both off. */
	send_host_command();
	const uint8_t event[] = { HCI_EVENT, 0x3e, 3, WAKE_IND, SLEEP_IND, WAKE_ACK };
	reply(event, sizeof event);
	now += 2000;
	bt_qca.lpm_poll();
	CHECK(fake.sleep_notes == 2 && bt_qca.lpm_get_next_ms() == 1);
	/* The same bytes inside a packet are data. */
	hci_poll();
	CHECK(fake.acks == 2);
	bt_qca.lpm_poll();
	CHECK(fake.sleep_notes == 3 && bt_qca.can_power_collapse());

	/* Both sides waking at once: its wake-up is not our answer. */
	const uint8_t crossing = WAKE_IND;
	reply(&crossing, 1);
	send_host_command();
	CHECK(fake.acks == 3 && fake.wakes == 4 && !bt_qca.can_power_collapse());
	send_from_chip(SLEEP_IND);
	now += 1000;
	bt_qca.lpm_poll();

	/* A chip that does not answer costs a bounded time, and is sent to
	 * all the same. */
	fake.ignores_wake = true;
	uint32_t before = now;
	send_host_command();
	CHECK(fake.wakes == 9 && now - before <= 510 && fake.resets == 6);
	bt_qca.stop();
	check_off();
}

static uint8_t *load(const char *path, uint32_t *size)
{
	FILE *file = fopen(path, "rb");
	CHECK(file);
	if (!file)
		exit(1);
	uint8_t *data = malloc(MAX_RECEIVED / 2);
	*size = (uint32_t)fread(data, 1, MAX_RECEIVED / 2, file);
	fclose(file);
	return data;
}

int main(int argc, char **argv)
{
	fake.received = malloc(MAX_RECEIVED);
	patch_size = 5 * 243 + 100;
	patch_file = calloc(1, patch_size);
	for (uint32_t i = QCA_PATCH_HEADER; i < patch_size; i++)
		patch_file[i] = (uint8_t)(i * 7);
	put_header(patch_file, 1, patch_size - 4);
	nvm_source = malloc(256);
	nvm_size = make_nvm(nvm_source, true);

	test_patch_header();
	test_nvm(false);
	test_nvm(true);
	for (uint8_t mode = 0; mode < 4; mode++)
		test_start(mode);
	test_failures();
	test_sleep();
	if (argc > 2) {
		free(patch_file);
		free(nvm_source);
		patch_file = load(argv[1], &patch_size);
		nvm_source = load(argv[2], &nvm_size);
		struct qca_patch patch;
		CHECK(!qca_patch_parse(patch_file, &patch) && patch.size == patch_size);
		test_start(patch.download_mode);
		printf("qca_bt_test: real files sent: patch %u bytes, mode %u, rom %04x; nvm %u bytes\n",
		       patch.size, patch.download_mode, patch.rom_build, nvm_size);
	}
	free(patch_file);
	free(nvm_source);
	free(fake.received);
	puts(failures ? "qca_bt_test: FAILED" : "qca_bt_test: ok");
	return failures != 0;
}
