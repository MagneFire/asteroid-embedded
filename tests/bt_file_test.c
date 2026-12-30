/* File transfers over Bluetooth with the real file table. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"

#undef STAGE_BASE
#undef STAGE_SIZE
#define STAGE_SIZE 0x40000
#define STAGE_BASE stage
static uint8_t stage[STAGE_SIZE];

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

static uint8_t installed[70000];
static unsigned base_reads;

const char *update_read_base(uint8_t *base, uint32_t size, uint32_t crc)
{
	CHECK(base == stage + STAGE_SIZE / 2 && size <= STAGE_SIZE / 2);
	base_reads++;
	if (size > sizeof installed)
		return "larger than the partition";
	memcpy(base, installed, size);
	return crc32(0, base, size) == crc ? NULL : "the partition holds another image";
}

static const char *no_installed;

const char *update_read_installed(uint32_t max, uint32_t *size, uint32_t *crc)
{
	CHECK(max == STAGE_SIZE / 2);
	*size = no_installed ? 0 : sizeof installed;
	*crc = no_installed ? 0 : crc32(0, installed, sizeof installed);
	return no_installed;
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

static const uint8_t *source = image;

static void send_piece(uint32_t offset, uint32_t len)
{
	uint8_t piece[BT_GATT_VALUE_MAX];
	put_le32(piece, offset);
	memcpy(piece + 4, source + offset, len);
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

	uint8_t longest_name[sizeof request];
	memset(longest_name, 'a', sizeof longest_name);
	longest_name[0] = FILE_OPEN;
	CHECK(host_write(CHR_CONTROL, longest_name, sizeof longest_name) ==
	      BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN);
	CHECK(ask(longest_name, OPEN_SIZE + ADB_NAME_MAX).status == FILE_E_BUSY);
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

static uint8_t packed[300000];

static uint32_t store_blocks(uint32_t out, const uint8_t *data, uint32_t len)
{
	while (len) {
		uint32_t part = len < 65535 ? len : 65535;
		packed[out++] = part == len;
		put_le32(packed + out, part | (part ^ 0xffff) << 16);
		memcpy(packed + out + 4, data, part);
		out += 4 + part;
		data += part;
		len -= part;
	}
	return out;
}

static uint32_t pack(const uint8_t *data, uint32_t len)
{
	static const uint8_t header[GZIP_HEADER_SIZE] = { 0x1f, 0x8b, 8 };
	memcpy(packed, header, sizeof header);
	return store_blocks(sizeof header, data, len) + GZIP_TRAILER_SIZE;
}

static struct answer ask_open_gzip(const char *name, uint32_t size, uint32_t crc, uint32_t length)
{
	uint8_t data[OPEN_GZIP_SIZE + ADB_NAME_MAX] = { FILE_OPEN_GZIP };
	put_le32(data + 1, size);
	put_le32(data + 5, crc);
	put_le32(data + 9, length);
	memcpy(data + OPEN_GZIP_SIZE, name, strlen(name));
	return ask(data, OPEN_GZIP_SIZE + (unsigned)strlen(name));
}

static enum file_status send_packed(uint32_t from, uint32_t length)
{
	struct answer answer;
	source = packed;
	send_range(from, length);
	source = image;
	bt_file_poll();
	while (next_answer(&answer))
		CHECK(answer.code == FILE_PROGRESS && answer.status == FILE_OK);
	return ask_op(FILE_FINISH).status;
}

static void test_gzip(void)
{
	uint32_t crc = crc32(0, image, sizeof image), length = pack(image, sizeof image);
	open_link();
	CHECK(ask_open_gzip("/mcu.gz", sizeof image, crc, length).status == FILE_OK);
	source = packed;
	send_range(0, 1000);
	source = image;
	bt_file_disconnected();
	open_link();
	struct adb_file *file = adb_fs_find("/mcu.gz");
	CHECK(ask_open_gzip("/mcu.gz", sizeof image, crc, length).value == 1000);
	CHECK(send_packed(1000, length) == FILE_OK);
	CHECK(file->size == sizeof image && !memcmp(file->data, image, sizeof image));

	static const uint8_t letters[] = { 0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
					   0x02, 0x03, 0x4b, 0x4c, 0x1c, 0x05, 0xa3, 0x60,
					   0x14, 0x0c, 0x77, 0x00, 0x00, 0x03, 0xda, 0x38,
					   0x9a, 0xe8, 0x03, 0x00, 0x00 };
	static uint8_t unpacked[1000];
	memset(unpacked, 'a', sizeof unpacked);
	memcpy(packed, letters, sizeof letters);
	CHECK(ask_open_gzip("/letters", 1000, crc32(0, unpacked, 1000), sizeof letters).status ==
	      FILE_OK);
	CHECK(send_packed(0, sizeof letters) == FILE_OK);
	CHECK(!memcmp(adb_fs_find("/letters")->data, unpacked, 1000));
	adb_fs_rm("/letters");
	pack(image, sizeof image);

	CHECK(ask_open("/mcu.gz", sizeof image, crc).value == 0);
	send_range(0, 1000);
	CHECK(ask_open_gzip("/mcu.gz", sizeof image, crc, length).value == 0);

	static const struct {
		uint32_t size, crc, cut;
		int damaged;
		enum file_status status;
	} cases[] = {
		{ 0, 1, 0, -1, FILE_E_CHECKSUM },
		{ 1, 0, 0, -1, FILE_E_GZIP },
		{ (uint32_t)-1, 0, 0, -1, FILE_E_GZIP },
		{ 0, 0, 100, -1, FILE_E_GZIP },
		{ 0, 0, 0, 0, FILE_E_GZIP },
		{ 0, 0, 0, 3, FILE_E_GZIP },
	};

	for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
		uint32_t sent = length - cases[i].cut;
		if (cases[i].damaged >= 0)
			packed[cases[i].damaged] ^= 8;
		CHECK(ask_open_gzip("/mcu.gz", sizeof image + cases[i].size, crc + cases[i].crc,
				    sent)
			      .status == FILE_OK);
		CHECK(send_packed(0, sent) == cases[i].status && !adb_fs_find("/mcu.gz"));
		if (cases[i].damaged >= 0)
			packed[cases[i].damaged] ^= 8;
	}
	CHECK(ask_open_gzip("/short", 10, 0, 5).status == FILE_OK);
	CHECK(send_packed(0, 5) == FILE_E_GZIP);

	uint32_t room = ADB_FILE_MAX - 1000;
	CHECK(ask_open_gzip("/fits", 1000, 0, room).status == FILE_OK);
	CHECK(ask_open_gzip("/fits", 1000, 0, room + 1).status == FILE_E_SIZE);
	CHECK(ask_open_gzip("/fits", ADB_FILE_MAX + 1, 0, 1).status == FILE_E_SIZE);
	CHECK(ask_open_gzip("/fits", 1000, 0, UINT32_MAX).status == FILE_E_SIZE);
	CHECK(!adb_fs_find("/fits"));
	bt_file_disconnected();
}

#define BASE_SIZE 60000
#define NEW_SIZE  50000

/* Makes the first half from the base and stores the second half. */
static uint32_t pack_delta(const uint8_t *data)
{
	static uint8_t delta[2 * DELTA_RECORD_SIZE + NEW_SIZE];
	const uint32_t half = NEW_SIZE / 2;
	uint8_t *add = delta + 2 * DELTA_RECORD_SIZE;
	memset(delta, 0, sizeof delta);
	put_le32(delta + 8, BASE_SIZE / 2);
	put_le32(delta + 12, half);
	put_le32(delta + 16, half);
	for (uint32_t i = 0; i < half; i++)
		add[i] = (uint8_t)(data[i] - installed[BASE_SIZE / 2 + i]);
	memcpy(add + half, data + half, half);
	return store_blocks(0, delta, sizeof delta);
}

static struct answer ask_open_delta(const char *name, const struct open_request *wanted)
{
	uint8_t data[OPEN_DELTA_SIZE + ADB_NAME_MAX] = { FILE_OPEN_DELTA };
	put_le32(data + 1, wanted->size);
	put_le32(data + 5, wanted->crc);
	put_le32(data + 9, wanted->length);
	put_le32(data + 13, wanted->base_size);
	put_le32(data + 17, wanted->base_crc);
	memcpy(data + OPEN_DELTA_SIZE, name, strlen(name));
	return ask(data, OPEN_DELTA_SIZE + (unsigned)strlen(name));
}

static void test_delta(void)
{
	for (unsigned i = 0; i < sizeof installed; i++)
		installed[i] = (uint8_t)(i * 3 + i / 253);
	const struct open_request fine = {
		.size = NEW_SIZE,
		.crc = crc32(0, image, NEW_SIZE),
		.length = pack_delta(image),
		.base_size = BASE_SIZE,
		.base_crc = crc32(0, installed, BASE_SIZE),
	};
	struct open_request wanted = fine;
	open_link();

	CHECK(ask_open_delta("/mcu.new", &fine).status == FILE_OK && base_reads == 1);
	source = packed;
	send_range(0, 1000);
	source = image;
	bt_file_disconnected();
	open_link();
	struct answer answer = ask_open_delta("/mcu.new", &fine);
	CHECK(answer.status == FILE_OK && answer.value == 1000 && answer.extra == WINDOW_SIZE);
	CHECK(base_reads == 1);
	CHECK(send_packed(1000, fine.length) == FILE_OK);
	const struct adb_file *file = adb_fs_find("/mcu.new");
	CHECK(file && file->size == NEW_SIZE && !memcmp(file->data, image, NEW_SIZE));

	CHECK(ask_open_delta("/mcu.new", &fine).status == FILE_OK);
	source = packed;
	send_range(0, 1000);
	source = image;
	wanted.base_size = 512;
	wanted.base_crc = crc32(0, installed, 512);
	base_reads = 0;
	answer = ask_open_delta("/mcu.new", &wanted);
	CHECK(answer.status == FILE_OK && !answer.value && base_reads == 1);
	CHECK(send_packed(0, fine.length) == FILE_E_DELTA && !adb_fs_find("/mcu.new"));

	wanted = fine;
	wanted.base_crc ^= 1;
	CHECK(ask_open_delta("/mcu.new", &wanted).status == FILE_E_BASE);
	CHECK(!adb_fs_find("/mcu.new") && !bt_file_is_active());
	wanted = fine;
	wanted.base_size = sizeof installed + 1;
	CHECK(ask_open_delta("/mcu.new", &wanted).status == FILE_E_BASE);

	wanted = fine;
	wanted.crc ^= 1;
	CHECK(ask_open_delta("/mcu.new", &wanted).status == FILE_OK);
	CHECK(send_packed(0, fine.length) == FILE_E_CHECKSUM && !adb_fs_find("/mcu.new"));

	for (int i = -1; i <= 1; i += 2) {
		wanted = fine;
		wanted.size += (uint32_t)i;
		CHECK(ask_open_delta("/mcu.new", &wanted).status == FILE_OK);
		CHECK(send_packed(0, fine.length) == FILE_E_DELTA && !adb_fs_find("/mcu.new"));
	}
	wanted = fine;
	wanted.length -= 100;
	CHECK(ask_open_delta("/mcu.new", &wanted).status == FILE_OK);
	CHECK(send_packed(0, wanted.length) == FILE_E_DELTA && !adb_fs_find("/mcu.new"));

	/* The base and the unpacked delta share one half, the file and the delta the other. */
	static const struct {
		uint32_t size, length, base_size;
	} large[] = {
		{ STAGE_SIZE / 2 - BASE_SIZE + 1, 1000, BASE_SIZE },
		{ NEW_SIZE, 1000, STAGE_SIZE / 2 + 1 },
		{ NEW_SIZE, 1000, UINT32_MAX },
		{ UINT32_MAX, 1000, BASE_SIZE },
		{ NEW_SIZE, UINT32_MAX, BASE_SIZE },
		{ NEW_SIZE, ADB_BIG_MAX - NEW_SIZE + 1, BASE_SIZE },
	};

	base_reads = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(large); i++) {
		wanted = fine;
		wanted.size = large[i].size;
		wanted.length = large[i].length;
		wanted.base_size = large[i].base_size;
		CHECK(ask_open_delta("/mcu.new", &wanted).status == FILE_E_SIZE);
		CHECK(!adb_fs_find("/mcu.new") && !base_reads);
	}

	wanted = fine;
	wanted.size = STAGE_SIZE / 2 - BASE_SIZE;
	static uint8_t zeros[STAGE_SIZE / 2 - BASE_SIZE + DELTA_RECORD_SIZE];
	put_le32(zeros + 4, wanted.size);
	wanted.length = store_blocks(0, zeros, sizeof zeros);
	CHECK(ask_open_delta("/mcu.new", &wanted).status == FILE_OK);
	CHECK(send_packed(0, wanted.length) == FILE_E_DELTA);
	bt_file_disconnected();
}

static void test_base(void)
{
	open_link();
	CHECK(ask_open("/f", 1000, crc32(0, image, 1000)).status == FILE_OK);
	send_range(0, 500);
	struct answer answer = ask_op(FILE_BASE);
	CHECK(answer.status == FILE_OK && answer.value == sizeof installed &&
	      answer.extra == crc32(0, installed, sizeof installed));
	no_installed = "not an Android boot image";
	answer = ask_op(FILE_BASE);
	CHECK(answer.status == FILE_E_BASE && !answer.value && !answer.extra);
	no_installed = NULL;

	send_range(500, 1000);
	bt_file_poll();
	while (next_answer(&answer))
		CHECK(answer.code == FILE_PROGRESS && answer.status == FILE_OK);
	CHECK(ask_op(FILE_FINISH).status == FILE_OK);
	adb_fs_rm("/f");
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
	test_gzip();
	test_delta();
	test_base();
	test_replaced();
	test_download();
	if (stub_failures)
		return 1;
	puts("bt_file_test: ok");
	return 0;
}
