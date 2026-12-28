/* The Bluetooth host for the test of a single service. */
#ifndef BT_GATT_FAKE_H
#define BT_GATT_FAKE_H
#include <stdio.h>
#include <string.h>
#include "../src/bt/gatt.h"
#include "stubs.h"

#define CONN 1

static bool secure = true, in_callback;
static int notify_error;
static unsigned link_room = UINT32_MAX;
static unsigned value_max = BT_GATT_VALUE_MAX;
static const uint8_t *written;
static uint16_t written_len;
static unsigned activity;

static const struct ble_gatt_svc_def *service;

/* Defined by the test. */
static void notified(uint16_t handle, const uint8_t *data, unsigned len);

bool bt_gatt_is_link_secure(uint16_t conn)
{
	return secure && conn == CONN;
}

unsigned bt_gatt_get_value_max(void)
{
	return value_max;
}

void bt_gatt_note_activity(void)
{
	activity++;
}

int bt_gatt_send(uint16_t handle, const void *data, unsigned len)
{
	CHECK(!in_callback && len && len <= value_max);
	if (!secure)
		return BLE_HS_EAUTHEN;
	if (notify_error)
		return notify_error;
	if (!link_room)
		return BLE_HS_ENOMEM;
	link_room--;
	notified(handle, data, len);
	return 0;
}

int ble_hs_mbuf_to_flat(const struct os_mbuf *om_chain, void *flat, uint16_t max, uint16_t *len)
{
	if (written_len > max)
		return BLE_HS_EMSGSIZE;
	memcpy(flat, written, written_len);
	*len = written_len;
	return 0;
}

int ble_gatts_count_cfg(const struct ble_gatt_svc_def *defs)
{
	return 0;
}

int ble_gatts_add_svcs(const struct ble_gatt_svc_def *svcs)
{
	uint16_t handle = 40;
	service = svcs;
	for (const struct ble_gatt_chr_def *chr = svcs->characteristics; chr->uuid; chr++)
		if (chr->val_handle)
			*chr->val_handle = handle += 3;
	return 0;
}

static const struct ble_gatt_chr_def *find_chr(uint16_t short_uuid)
{
	const struct ble_gatt_chr_def *chr = service->characteristics;
	while (chr->uuid && ble_uuid_cmp(chr->uuid, UUID128(short_uuid)))
		chr++;
	CHECK(chr->uuid);
	return chr;
}

static int host_write(uint16_t short_uuid, const void *data, unsigned len)
{
	struct ble_gatt_access_ctxt ctxt = { .op = BLE_GATT_ACCESS_OP_WRITE_CHR };
	const struct ble_gatt_chr_def *chr = find_chr(short_uuid);
	written = data;
	written_len = (uint16_t)len;
	in_callback = true;
	int ret = chr->access_cb(CONN, 0, &ctxt, chr->arg);
	in_callback = false;
	return ret;
}

int ble_uuid_cmp(const ble_uuid_t *uuid1, const ble_uuid_t *uuid2)
{
	return memcmp(uuid1, uuid2, sizeof(ble_uuid128_t));
}

static void check_flags(void)
{
	for (const struct ble_gatt_chr_def *chr = service->characteristics; chr->uuid; chr++) {
		if (chr->flags & (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP)) {
			CHECK(chr->flags & BLE_GATT_CHR_F_WRITE_ENC);
			CHECK(chr->flags & BLE_GATT_CHR_F_WRITE_AUTHEN);
		}
		if (chr->flags & BLE_GATT_CHR_F_NOTIFY) {
			CHECK(chr->flags & BLE_GATT_CHR_F_READ_ENC);
			CHECK(chr->flags & BLE_GATT_CHR_F_READ_AUTHEN);
		}
		CHECK(!(chr->flags & BLE_GATT_CHR_F_READ));
	}
}
#endif
