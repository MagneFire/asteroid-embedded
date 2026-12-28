/* File transfers over Bluetooth with the real file table. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "../src/bt/gatt_file.c"
#include "bt_gatt_fake.h"

int stub_failures;

#define PIECE (BT_GATT_VALUE_MAX - 4)

struct answer {
	uint8_t code, status;
	uint32_t value, extra;
};

static struct answer answers[256];
static unsigned answer_count, answer_next;
static uint8_t image[200000], got[200000];
static uint32_t got_len;
static unsigned pieces;

static void notified(uint16_t handle, const uint8_t *data, unsigned len)
{
	if (handle == control_handle) {
		CHECK(len == REPLY_SIZE && answer_count < ARRAY_SIZE(answers));
		answers[answer_count++] =
			(struct answer){ data[0], data[1], le32(data + 2), le32(data + 6) };
		return;
	}
	CHECK(handle == data_handle && len > 4);
	uint32_t offset = le32(data);
	CHECK(offset + len - 4 <= sizeof got);
	memcpy(got + offset, data + 4, len - 4);
	got_len = offset + len - 4;
	pieces++;
}

uint32_t rtc_read(void)
{
	return 1234;
}

static bool next_answer(struct answer *answer)
{
	if (answer_next == answer_count) {
		answer_next = answer_count = 0;
		return false;
	}
	*answer = answers[answer_next++];
	return true;
}

static bool idle(void)
{
	struct answer answer;
	return !next_answer(&answer);
}

static void open_link(void)
{
	secure = true;
	link_room = UINT32_MAX;
	value_max = BT_GATT_VALUE_MAX;
	answer_count = answer_next = 0;
	bt_file_set_subscribed(control_handle, true);
	bt_file_set_subscribed(data_handle, true);
}

static struct answer ask(const uint8_t *data, unsigned len)
{
	struct answer answer = { 0 };
	CHECK(host_write(CHR_CONTROL, data, len) == 0);
	bt_file_poll();
	CHECK(next_answer(&answer) && answer.code == data[0]);
	return answer;
}

static struct answer ask_open(const char *name, uint32_t size, uint32_t crc)
{
	uint8_t data[OPEN_SIZE + ADB_NAME_MAX] = { FILE_OPEN };
	put_le32(data + 1, size);
	put_le32(data + 5, crc);
	memcpy(data + OPEN_SIZE, name, strlen(name));
	return ask(data, OPEN_SIZE + (unsigned)strlen(name));
}

static struct answer ask_read(const char *name, uint32_t offset)
{
	uint8_t data[READ_SIZE + ADB_NAME_MAX] = { FILE_READ };
	put_le32(data + 1, offset);
	memcpy(data + READ_SIZE, name, strlen(name));
	got_len = pieces = 0;
	return ask(data, READ_SIZE + (unsigned)strlen(name));
}

static struct answer ask_op(uint8_t code)
{
	return ask(&code, 1);
}

static void send_piece(uint32_t offset, uint32_t len)
{
	uint8_t piece[BT_GATT_VALUE_MAX];
	put_le32(piece, offset);
	memcpy(piece + 4, image + offset, len);
	CHECK(host_write(CHR_DATA, piece, 4 + len) == 0);
}

static void send_range(uint32_t from, uint32_t end)
{
	while (from < end) {
		uint32_t len = end - from < PIECE ? end - from : PIECE;
		send_piece(from, len);
		from += len;
	}
}

static void test_security(void)
{
	static const uint8_t abort_op = FILE_ABORT;
	check_flags();
	CHECK(find_chr(CHR_DATA)->flags & BLE_GATT_CHR_F_WRITE_NO_RSP);
	CHECK(host_write(CHR_CONTROL, &abort_op, 1) == BLE_ATT_ERR_CCCD_IMPORER_CONF);
	open_link();
	secure = false;
	CHECK(host_write(CHR_CONTROL, &abort_op, 1) == BLE_ATT_ERR_INSUFFICIENT_AUTHEN);
	CHECK(host_write(CHR_DATA, image, 10) == BLE_ATT_ERR_INSUFFICIENT_AUTHEN);
	bt_file_poll();
	CHECK(idle() && !bt_file_is_active());
	bt_file_disconnected();
}

static void test_requests(void)
{
	open_link();
	CHECK(ask_op(99).status == FILE_E_REQUEST);
	CHECK(ask_op(FILE_OPEN).status == FILE_E_REQUEST);
	CHECK(ask_op(FILE_READ).status == FILE_E_REQUEST);
	CHECK(ask_op(FILE_FINISH).status == FILE_E_REQUEST);
	CHECK(ask_op(FILE_ABORT).status == FILE_OK);
	CHECK(ask_open("", 1, 0).status == FILE_E_REQUEST);
	CHECK(ask((const uint8_t *)"\1\0\0\0\0\0\0\0\0a\0b", 12).status == FILE_E_REQUEST);
	CHECK(ask_read("/none", 0).status == FILE_E_NOT_FOUND);

	static const uint8_t abort_op = FILE_ABORT;
	link_room = 0;
	CHECK(host_write(CHR_CONTROL, &abort_op, 1) == 0 && bt_file_is_active());
	CHECK(host_write(CHR_CONTROL, &abort_op, 1) == BLE_ATT_ERR_PROC_IN_PROGRESS);
	bt_file_poll();
	CHECK(host_write(CHR_CONTROL, &abort_op, 1) == BLE_ATT_ERR_PROC_IN_PROGRESS);
	link_room = UINT32_MAX;
	bt_file_poll();
	struct answer answer;
	CHECK(next_answer(&answer) && answer.code == FILE_ABORT && idle());

	uint8_t longest_name[OPEN_SIZE + ADB_NAME_MAX];
	memset(longest_name, 'a', sizeof longest_name);
	longest_name[0] = FILE_OPEN;
	CHECK(host_write(CHR_CONTROL, longest_name, sizeof longest_name) ==
	      BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN);
	send_piece(0, 10);
	bt_file_poll();
	CHECK(idle() && !bt_file_is_active());
	bt_file_disconnected();
}

static void test_upload(void)
{
	uint32_t crc = crc32(0, image, sizeof image);
	open_link();
	struct answer answer = ask_open("/mcu.bin", sizeof image, crc);
	CHECK(answer.status == FILE_OK && !answer.value && answer.extra == WINDOW_SIZE);
	CHECK(bt_file_is_active());
	struct adb_file *file = adb_fs_find("/mcu.bin");
	CHECK(file && file->writing && !adb_fs_pin(file, true));
	CHECK(ask_op(FILE_FINISH).status == FILE_E_INCOMPLETE);

	uint32_t sent = 0, acknowledged = 0;
	unsigned acknowledgements = 0;
	while (acknowledged < sizeof image) {
		uint32_t end = acknowledged + WINDOW_SIZE;
		if (end > sizeof image)
			end = sizeof image;
		while (sent < end && sent + PIECE <= end) {
			send_piece(sent, PIECE);
			sent += PIECE;
		}
		if (end == sizeof image && sent < end) {
			send_piece(sent, end - sent);
			sent = end;
		}
		bt_file_poll();
		uint32_t before = acknowledged;
		while (next_answer(&answer)) {
			CHECK(answer.code == FILE_PROGRESS && answer.status == FILE_OK);
			acknowledged = answer.value;
			acknowledgements++;
		}
		CHECK(acknowledged > before && sent - acknowledged < ACK_SIZE + PIECE);
		if (acknowledged == before)
			return;
	}
	CHECK(acknowledgements <= sizeof image / ACK_SIZE + 1);
	answer = ask_op(FILE_FINISH);
	CHECK(answer.status == FILE_OK && answer.value == sizeof image);
	CHECK(!file->writing && file->size == sizeof image && file->mtime == 1234);
	CHECK(!memcmp(file->data, image, sizeof image) && !bt_file_is_active());
	CHECK(ask_op(FILE_FINISH).status == FILE_E_REQUEST);

	CHECK(ask_open("/wrong", 1000, crc).status == FILE_OK);
	send_range(0, 1000);
	bt_file_poll();
	CHECK(next_answer(&answer) && answer.value == 1000);
	CHECK(ask_op(FILE_FINISH).status == FILE_E_CHECKSUM && !adb_fs_find("/wrong"));

	CHECK(ask_open("/large", ADB_FILE_MAX + 1, 0).status == FILE_E_SIZE);
	CHECK(!adb_fs_find("/large"));
	CHECK(ask_open("/empty", 0, 0).status == FILE_OK);
	CHECK(ask_op(FILE_FINISH).status == FILE_OK && adb_fs_find("/empty"));
	adb_fs_rm("/empty");
	bt_file_disconnected();
}

static void test_gaps(void)
{
	struct answer answer;
	open_link();
	CHECK(ask_open("/gap", 1500, crc32(0, image, 1500)).status == FILE_OK);
	send_piece(0, 200);
	send_piece(400, 200);
	send_piece(600, 200);
	bt_file_poll();
	CHECK(next_answer(&answer) && answer.status == FILE_E_GAP && answer.value == 200);
	send_piece(800, 200);
	bt_file_poll();
	CHECK(idle());
	send_piece(200, 200);
	send_piece(0, 200);
	send_piece(200, 200);
	send_piece(100, 200);
	send_piece(400, 200);
	CHECK(upload.received == 600);
	bt_file_poll();
	CHECK(idle());
	send_piece(800, 200);
	bt_file_poll();
	CHECK(next_answer(&answer) && answer.status == FILE_E_GAP && answer.value == 600);
	send_piece(800, 200);
	bt_file_poll();
	CHECK(idle());
	answer = ask_open("/gap", 1500, crc32(0, image, 1500));
	CHECK(answer.status == FILE_OK && answer.value == 600);
	send_piece(800, 200);
	bt_file_poll();
	CHECK(next_answer(&answer) && answer.status == FILE_E_GAP);
	send_range(600, 1500);
	send_piece(1500, 10);
	send_piece(1490, 20);
	bt_file_poll();
	CHECK(next_answer(&answer) && answer.value == 1500);
	CHECK(ask_op(FILE_FINISH).status == FILE_OK);
	CHECK(!memcmp(adb_fs_find("/gap")->data, image, 1500));
	adb_fs_rm("/gap");
	bt_file_disconnected();
}

static void test_resume(void)
{
	uint32_t crc = crc32(0, image, 50000);
	open_link();
	CHECK(ask_open("/resume", 50000, crc).status == FILE_OK);
	send_range(0, 20000);
	bt_file_disconnected();
	CHECK(!bt_file_is_active());
	struct adb_file *file = adb_fs_find("/resume");
	CHECK(file && file->partial && !adb_fs_pin(file, true));
	CHECK(host_write(CHR_DATA, image, 10) == BLE_ATT_ERR_CCCD_IMPORER_CONF);

	open_link();
	CHECK(ask_read("/resume", 0).status == FILE_E_BUSY);
	struct answer answer = ask_open("/resume", 50000, crc);
	CHECK(answer.status == FILE_OK && answer.value == 20000 && !file->partial);
	send_range(20000, 50000);
	bt_file_poll();
	while (next_answer(&answer))
		;
	CHECK(ask_op(FILE_FINISH).status == FILE_OK);
	CHECK(!memcmp(file->data, image, 50000));

	CHECK(ask_open("/resume", 50000, crc).value == 0);
	send_range(0, 1000);
	bt_file_disconnected();
	open_link();
	CHECK(ask_open("/resume", 50000, crc + 1).value == 0);
	send_range(0, 1000);
	CHECK(ask_open("/other", 50000, crc + 1).value == 0);
	CHECK(!adb_fs_find("/resume") && adb_fs_find("/other"));
	CHECK(ask_op(FILE_ABORT).status == FILE_OK && !adb_fs_find("/other"));
	CHECK(!bt_file_is_active());
	bt_file_disconnected();
}

static void test_replaced(void)
{
	static const uint8_t other[100] = { 1, 2, 3 };
	uint32_t crc = crc32(0, image, 5000);
	for (unsigned i = 0; i < 3; i++) {
		open_link();
		CHECK(ask_open("/shared", 5000, crc).value == 0);
		send_range(0, 1000);
		CHECK(adb_fs_rm("/shared") && !adb_fs_create("/shared", FILE_MODE));
		bt_file_disconnected();

		struct adb_file *file = NULL;
		if (i == 0) {
			CHECK(adb_fs_write("/shared", FILE_MODE, 0, other, sizeof other));
		} else if (i == 1) {
			CHECK(!adb_fs_rm("/shared"));
		} else {
			file = adb_fs_create("/shared", FILE_MODE);
			CHECK(file);
			file->writing = true;
		}

		open_link();
		send_range(1000, 2000);
		bt_file_poll();
		CHECK(idle() && !bt_file_is_active());
		struct answer answer = ask_open("/shared", 5000, crc);
		CHECK(answer.status == (i == 2 ? FILE_E_BUSY : FILE_OK) && !answer.value);
		bt_file_disconnected();
		if (file) {
			CHECK(file->used && file->writing && !file->partial);
			file->writing = false;
		}
		CHECK(!adb_fs_rm("/shared"));
	}

	open_link();
	CHECK(adb_fs_write("/pinned", FILE_MODE, 0, other, sizeof other));
	adb_fs_pin(adb_fs_find("/pinned"), true);
	CHECK(ask_open("/pinned", 100, 0).status == FILE_E_BUSY);
	adb_fs_pin(adb_fs_find("/pinned"), false);
	char name[] = "/a";
	while (adb_fs_write(name, FILE_MODE, 0, other, sizeof other))
		name[1]++;
	CHECK(ask_open("/more", 100, 0).status == FILE_E_BUSY);
	while (--name[1] >= 'a')
		adb_fs_rm(name);
	adb_fs_rm("/pinned");
	bt_file_disconnected();
}

static void test_download(void)
{
	open_link();
	CHECK(adb_fs_write("/mcu.flash", FILE_MODE, 0, image, sizeof image));
	uint32_t crc = crc32(0, image, sizeof image);
	struct answer answer = ask_read("/mcu.flash", 0);
	CHECK(answer.status == FILE_OK && answer.value == sizeof image && answer.extra == crc);
	CHECK(bt_file_is_active() && pieces == SENDS_PER_POLL);
	link_room = 3;
	unsigned before = pieces;
	bt_file_poll();
	bt_file_poll();
	CHECK(pieces == before + 3);
	link_room = UINT32_MAX;
	while (bt_file_is_active())
		bt_file_poll();
	CHECK(got_len == sizeof image && !memcmp(got, image, sizeof image));
	CHECK(pieces == (sizeof image + PIECE - 1) / PIECE);

	memset(got, 0, sizeof got);
	value_max = 20;
	CHECK(ask_read("/mcu.flash", 199000).value == sizeof image);
	while (bt_file_is_active())
		bt_file_poll();
	CHECK(pieces == 63 && !got[198999] && !memcmp(got + 199000, image + 199000, 1000));
	CHECK(ask_read("/mcu.flash", sizeof image).status == FILE_OK && !bt_file_is_active());
	CHECK(ask_read("/mcu.flash", sizeof image + 1).status == FILE_E_REQUEST);

	CHECK(ask_read("/mcu.flash", 0).status == FILE_OK && bt_file_is_active());
	CHECK(ask_op(FILE_ABORT).status == FILE_OK && !bt_file_is_active());
	CHECK(ask_read("/mcu.flash", 0).status == FILE_OK);
	bt_file_disconnected();
	CHECK(!bt_file_is_active());
	open_link();
	CHECK(ask_read("/mcu.flash", 0).status == FILE_OK);
	adb_fs_rm("/mcu.flash");
	bt_file_poll();
	bt_file_poll();
	CHECK(next_answer(&answer) && answer.code == FILE_READ &&
	      answer.status == FILE_E_NOT_FOUND);
	CHECK(!bt_file_is_active());

	bt_file_set_subscribed(data_handle, false);
	CHECK(adb_fs_write("/small", FILE_MODE, 0, image, 10));
	CHECK(ask_read("/small", 0).status == FILE_E_REQUEST);
	adb_fs_rm("/small");
	bt_file_disconnected();
}

int main(void)
{
	for (unsigned i = 0; i < sizeof image; i++)
		image[i] = (uint8_t)(i * 7 + i / 251);
	CHECK(bt_file_init() == 0);
	test_security();
	test_requests();
	test_upload();
	test_gaps();
	test_resume();
	test_replaced();
	test_download();
	if (stub_failures)
		return 1;
	puts("bt_file_test: ok");
	return 0;
}
