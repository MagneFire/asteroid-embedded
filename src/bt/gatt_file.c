/* The files of adb push and pull. Numbers are little-endian.
 *
 * e001 takes requests and notifies a reply to each: the request's number,
 * a file_status and two 32-bit values.
 *
 *   FILE_OPEN size32 crc32 name                  offset to send from, window
 *   FILE_OPEN_GZIP size32 crc32 length32 name    the same
 *   FILE_OPEN_DELTA size32 crc32 length32 base_size32 base_crc32 name
 *                                                the same
 *   FILE_FINISH                                  size
 *   FILE_ABORT
 *   FILE_READ offset32 name                      size, CRC-32
 *   FILE_BASE                                    size, CRC-32
 *
 * e002 carries the file in pieces of a 32-bit offset and the data. Pieces
 * can get lost: FILE_PROGRESS notifies the offset reached every ACK_SIZE
 * bytes, and with FILE_E_GAP the offset to send from again.
 *
 * The gzip file has no optional fields, size32 and crc32 are those of the
 * unpacked file. It is unpacked from the end of the buffer to its start, so
 * both have to fit.
 *
 * The delta is raw deflate data, see lib/delta.h. Its base is the start of
 * the partition that updates go to, FILE_BASE tells which image is there. */
#include <string.h>
#include "asteroid.h"
#include "lib/bytes.h"
#include "lib/crc32.h"
#include "lib/delta.h"
#include "lib/inflate.h"
#include "storage/update.h"
#include "usb/adb.h"
#include "bt.h"
#include "gatt.h"

#define CHR_CONTROL 0xe001
#define CHR_DATA    0xe002

#define WINDOW_SIZE    8192
#define ACK_SIZE       2048
#define SENDS_PER_POLL 8
#define FILE_MODE      0100644

enum file_op {
	FILE_OPEN = 1,
	FILE_FINISH,
	FILE_ABORT,
	FILE_READ,
	FILE_PROGRESS,
	FILE_OPEN_GZIP,
	FILE_OPEN_DELTA,
	FILE_BASE
};

enum file_status {
	FILE_OK,
	FILE_E_REQUEST,
	FILE_E_NOT_FOUND,
	FILE_E_BUSY,
	FILE_E_SIZE,
	FILE_E_INCOMPLETE,
	FILE_E_CHECKSUM,
	FILE_E_GAP,
	FILE_E_GZIP,
	FILE_E_DELTA,
	FILE_E_BASE
};

#define OPEN_SIZE       9
#define OPEN_GZIP_SIZE  13
#define OPEN_DELTA_SIZE 21
#define READ_SIZE       5
#define REPLY_SIZE      10

#define GZIP_HEADER_SIZE  10
#define GZIP_TRAILER_SIZE 8

static uint16_t control_handle, data_handle;
static bool control_subscribed, data_subscribed;

static uint8_t request[OPEN_DELTA_SIZE + ADB_NAME_MAX];
static uint16_t request_len;
static uint8_t reply[REPLY_SIZE];
static bool reply_due;

struct open_request {
	enum file_op code;
	uint32_t size, crc, length;
	uint32_t base_size, base_crc;
};

static struct {
	struct adb_file *file;
	bool open;
	char name[ADB_NAME_MAX];
	struct open_request request;
	uint32_t received;
	uint8_t *data;
	bool progress_due, gap_due, gap_sent;
} upload;

static struct {
	const struct adb_file *file;
	uint32_t size, offset;
} download;

static bool upload_can_resume(const struct open_request *wanted, const char *name)
{
	const struct open_request *opened = &upload.request;
	return upload.file && opened->code == wanted->code && opened->size == wanted->size &&
	       opened->crc == wanted->crc && opened->length == wanted->length &&
	       opened->base_size == wanted->base_size && opened->base_crc == wanted->base_crc &&
	       !strcmp(upload.name, name);
}

static void forget_replaced(void)
{
	const struct adb_file *file = upload.file;
	if (file && !upload.open &&
	    !(file->used && file->partial && !strcmp(file->name, upload.name)))
		upload.file = NULL;
}

static void drop_upload(void)
{
	forget_replaced();
	if (upload.file)
		adb_fs_remove(upload.file);
	upload.file = NULL;
	upload.open = false;
}

static void receive(const uint8_t *piece, uint32_t len)
{
	if (!upload.open || len <= 4)
		return;
	uint32_t offset = le32(piece), before = upload.received;
	len -= 4;
	if (offset != before) {
		if (offset > before && !upload.gap_sent)
			upload.gap_due = upload.gap_sent = true;
		return;
	}
	if (len > upload.request.length - before)
		return;
	memcpy(upload.data + before, piece + 4, len);
	upload.received += len;
	upload.gap_sent = false;
	if (upload.received / ACK_SIZE != before / ACK_SIZE ||
	    upload.received == upload.request.length)
		upload.progress_due = true;
	bt_gatt_note_activity();
}

static int access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	uint8_t piece[MYNEWT_VAL(BLE_ATT_PREFERRED_MTU)];
	uint16_t len = 0;
	if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
		return BLE_ATT_ERR_READ_NOT_PERMITTED;
	if (!bt_gatt_is_link_secure(conn))
		return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
	if (!control_subscribed)
		return BLE_ATT_ERR_CCCD_IMPORER_CONF;
	if ((uintptr_t)arg == CHR_DATA) {
		if (ble_hs_mbuf_to_flat(ctxt->om, piece, sizeof piece, &len))
			return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
		receive(piece, len);
		return 0;
	}
	if (request_len || reply_due)
		return BLE_ATT_ERR_PROC_IN_PROGRESS;
	if (ble_hs_mbuf_to_flat(ctxt->om, request, sizeof request - 1, &len) || !len)
		return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
	request[len] = 0;
	request_len = len;
	bt_gatt_note_activity();
	return 0;
}

static const struct ble_gatt_svc_def services[] = {
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID128(0xe071),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				{
					.uuid = UUID128(CHR_CONTROL),
					.access_cb = access,
					.arg = (void *)CHR_CONTROL,
					.flags = AUTH_WRITE | AUTH_NOTIFY,
					.val_handle = &control_handle,
				},
				{
					.uuid = UUID128(CHR_DATA),
					.access_cb = access,
					.arg = (void *)CHR_DATA,
					.flags = AUTH_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
						 AUTH_NOTIFY,
					.val_handle = &data_handle,
				},
				{ 0 },
			},
	},
	{ 0 },
};

int bt_file_init(void)
{
	int ret = ble_gatts_count_cfg(services);
	return ret ? ret : ble_gatts_add_svcs(services);
}

static void close_session(void)
{
	if (upload.open)
		upload.file->partial = true;
	upload.open = false;
	download.file = NULL;
	request_len = 0;
	reply_due = false;
}

void bt_file_set_subscribed(uint16_t attr, bool enabled)
{
	if (attr == data_handle)
		data_subscribed = enabled;
	if (attr != control_handle)
		return;
	control_subscribed = enabled;
	if (!enabled)
		close_session();
}

void bt_file_disconnected(void)
{
	control_subscribed = data_subscribed = false;
	close_session();
}

static bool notify(uint16_t handle, const void *data, unsigned len)
{
	int ret = bt_gatt_send(handle, data, len);
	if (ret && ret != BLE_HS_ENOMEM) {
		log_printf("bt: file notify failed: %d\n", ret);
		close_session();
	}
	return !ret;
}

static void put_reply(uint8_t *out, uint8_t code, enum file_status status, uint32_t value,
		      uint32_t extra)
{
	out[0] = code;
	out[1] = (uint8_t)status;
	put_le32(out + 2, value);
	put_le32(out + 6, extra);
}

#ifdef STAGE_BASE
/* Shared with update_flash(). The unpacked delta goes behind the base. */
#define BASE      ((uint8_t *)STAGE_BASE + STAGE_SIZE / 2)
#define BASE_ROOM (STAGE_SIZE / 2)

static enum file_status read_base(const struct open_request *wanted)
{
	/* An unpacked delta is larger than the file it makes. */
	if (wanted->base_size > BASE_ROOM || wanted->size > BASE_ROOM - wanted->base_size)
		return FILE_E_SIZE;
	const char *why = update_read_base(BASE, wanted->base_size, wanted->base_crc);
	if (why) {
		log_printf("bt: no delta: %s\n", why);
		return FILE_E_BASE;
	}
	return FILE_OK;
}

static enum file_status find_base(uint32_t *size, uint32_t *crc)
{
	const char *why = update_read_installed(BASE_ROOM, size, crc);
	if (why)
		log_printf("bt: no installed image: %s\n", why);
	return why ? FILE_E_BASE : FILE_OK;
}

static bool apply_delta(void)
{
	const struct open_request *opened = &upload.request;
	const struct delta_bytes base = { BASE, opened->base_size };
	uint8_t *unpacked = BASE + base.len;
	size_t size, used;
	int ret = deflate_decode(upload.data, opened->length, unpacked, BASE_ROOM - base.len, &size,
				 &used);
	if (ret) {
		log_printf("bt: %s does not unpack: %s\n", upload.name, inflate_strerror(ret));
		return false;
	}
	wdt_feed();
	const struct delta_bytes delta = { unpacked, size };
	return delta_apply(&base, &delta, upload.file->data, opened->size);
}
#else
static enum file_status read_base(const struct open_request *wanted)
{
	return FILE_E_BASE;
}

static enum file_status find_base(uint32_t *size, uint32_t *crc)
{
	return FILE_E_BASE;
}

static bool apply_delta(void)
{
	return false;
}
#endif

static enum file_status open_upload(const struct open_request *wanted, const char *name)
{
	download.file = NULL;
	forget_replaced();
	if (!upload_can_resume(wanted, name)) {
		bool unpacks = wanted->code != FILE_OPEN;
		drop_upload();
		struct adb_file *file = adb_fs_create(name, FILE_MODE);
		if (!file)
			return FILE_E_BUSY;
		if (wanted->size > file->cap ||
		    (unpacks && wanted->length > file->cap - wanted->size)) {
			adb_fs_remove(file);
			return FILE_E_SIZE;
		}
		if (wanted->code == FILE_OPEN_DELTA) {
			enum file_status status = read_base(wanted);
			if (status != FILE_OK) {
				adb_fs_remove(file);
				return status;
			}
		}
		file->writing = true;
		upload.file = file;
		upload.request = *wanted;
		upload.received = 0;
		upload.data = file->data + (unpacks ? file->cap - wanted->length : 0);
		memcpy(upload.name, name, strlen(name) + 1);
	}
	upload.file->partial = false;
	upload.open = true;
	upload.progress_due = upload.gap_due = upload.gap_sent = false;
	log_printf("bt: receiving %s, %lu of %lu bytes\n", name, upload.received, wanted->length);
	return FILE_OK;
}

static bool unpack(void)
{
	static const uint8_t header[4] = { 0x1f, 0x8b, 8, 0 };
	size_t size, used;
	if (upload.request.length < GZIP_HEADER_SIZE + GZIP_TRAILER_SIZE ||
	    memcmp(upload.data, header, sizeof header))
		return false;
	int ret = deflate_decode(upload.data + GZIP_HEADER_SIZE,
				 upload.request.length - GZIP_HEADER_SIZE - GZIP_TRAILER_SIZE,
				 upload.file->data, upload.request.size, &size, &used);
	if (ret)
		log_printf("bt: %s does not unpack: %s\n", upload.name, inflate_strerror(ret));
	return !ret && size == upload.request.size;
}

static enum file_status finish_upload(void)
{
	struct adb_file *file = upload.file;
	if (!upload.open)
		return FILE_E_REQUEST;
	if (upload.received != upload.request.length)
		return FILE_E_INCOMPLETE;
	wdt_feed();
	if (upload.request.code == FILE_OPEN_GZIP && !unpack()) {
		drop_upload();
		return FILE_E_GZIP;
	}
	if (upload.request.code == FILE_OPEN_DELTA && !apply_delta()) {
		drop_upload();
		return FILE_E_DELTA;
	}
	wdt_feed();
	if (crc32(0, file->data, upload.request.size) != upload.request.crc) {
		log_printf("bt: %s has a wrong checksum\n", upload.name);
		drop_upload();
		return FILE_E_CHECKSUM;
	}
	log_printf("bt: received %s\n", upload.name);
	file->size = upload.request.size;
	file->mtime = rtc_read();
	file->writing = false;
	upload.file = NULL;
	upload.open = false;
	return FILE_OK;
}

static enum file_status start_download(uint32_t offset, const char *name)
{
	const struct adb_file *file = adb_fs_find(name);
	download.file = NULL;
	if (!file)
		return FILE_E_NOT_FOUND;
	if (file->writing)
		return FILE_E_BUSY;
	if (offset > file->size || !data_subscribed)
		return FILE_E_REQUEST;
	download.file = file;
	download.size = file->size;
	download.offset = offset;
	return FILE_OK;
}

static void handle_request(void)
{
	uint8_t code = request[0];
	unsigned name_at = code == FILE_READ       ? READ_SIZE :
			   code == FILE_OPEN_GZIP  ? OPEN_GZIP_SIZE :
			   code == FILE_OPEN_DELTA ? OPEN_DELTA_SIZE :
						     OPEN_SIZE;
	const char *name = (const char *)request + name_at;
	bool named = request_len > name_at && strlen(name) == request_len - name_at;
	enum file_status status = FILE_E_REQUEST;
	uint32_t value = 0, extra = 0;

	if ((code == FILE_OPEN || code == FILE_OPEN_GZIP || code == FILE_OPEN_DELTA) && named) {
		struct open_request wanted = {
			.code = code,
			.size = le32(request + 1),
			.crc = le32(request + 5),
			.length = le32(request + (code == FILE_OPEN ? 1 : 9)),
		};
		if (code == FILE_OPEN_DELTA) {
			wanted.base_size = le32(request + 13);
			wanted.base_crc = le32(request + 17);
		}
		status = open_upload(&wanted, name);
		value = status == FILE_OK ? upload.received : 0;
		extra = WINDOW_SIZE;
	} else if (code == FILE_FINISH) {
		value = upload.request.size;
		status = finish_upload();
	} else if (code == FILE_ABORT) {
		download.file = NULL;
		drop_upload();
		status = FILE_OK;
	} else if (code == FILE_READ && named) {
		status = start_download(le32(request + 1), name);
		if (status == FILE_OK) {
			value = download.size;
			wdt_feed();
			extra = crc32(0, download.file->data, download.size);
		}
	} else if (code == FILE_BASE) {
		status = find_base(&value, &extra);
	}
	put_reply(reply, code, status, value, extra);
	request_len = 0;
	reply_due = true;
}

static void send_progress(void)
{
	uint8_t progress[REPLY_SIZE];
	put_reply(progress, FILE_PROGRESS, upload.gap_due ? FILE_E_GAP : FILE_OK, upload.received,
		  0);
	if (notify(control_handle, progress, sizeof progress))
		upload.progress_due = upload.gap_due = false;
}

static void send_pieces(void)
{
	for (unsigned i = 0; download.file && i < SENDS_PER_POLL; i++) {
		uint8_t piece[BT_GATT_VALUE_MAX];
		const struct adb_file *file = download.file;
		uint32_t left = download.size - download.offset;
		uint32_t len = bt_gatt_get_value_max();
		if (!file->used || file->writing || file->size != download.size) {
			put_reply(reply, FILE_READ, FILE_E_NOT_FOUND, 0, 0);
			reply_due = true;
			download.file = NULL;
			return;
		}
		len = len > 4 ? len - 4 : 0;
		if (len > left)
			len = left;
		if (len) {
			put_le32(piece, download.offset);
			memcpy(piece + 4, file->data + download.offset, len);
			if (!notify(data_handle, piece, 4 + len))
				return;
			download.offset += len;
		}
		if (download.offset == download.size)
			download.file = NULL;
	}
}

void bt_file_poll(void)
{
	if (!control_subscribed)
		return;
	if (request_len)
		handle_request();
	if (reply_due) {
		if (!notify(control_handle, reply, sizeof reply))
			return;
		reply_due = false;
	}
	if (upload.open && (upload.progress_due || upload.gap_due))
		send_progress();
	send_pieces();
}

bool bt_file_is_active(void)
{
	return request_len || reply_due || upload.open || download.file;
}
