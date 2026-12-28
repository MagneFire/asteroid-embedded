/* Notifications of the Bluetooth services, and who may subscribe to them. */
#include <string.h>
#include "asteroid.h"
#include "../src/bt/gatt.c"
#include "check.h"

#define CONN 1

static struct ble_gap_sec_state security;
static bool linked;
static const struct ble_gatt_svc_def *table;
static unsigned notified;
static uint16_t notified_conn, notified_handle;

int ble_gap_conn_find(uint16_t handle, struct ble_gap_conn_desc *desc)
{
	if (!linked || handle != CONN)
		return BLE_HS_ENOTCONN;
	memset(desc, 0, sizeof *desc);
	desc->sec_state = security;
	return 0;
}

int ble_gatts_notify_custom(uint16_t handle, uint16_t att_handle, struct os_mbuf *om_chain)
{
	notified++;
	notified_conn = handle;
	notified_handle = att_handle;
	return 0;
}

struct os_mbuf *ble_hs_mbuf_from_flat(const void *buf, uint16_t len)
{
	static struct os_mbuf mbuf;
	return &mbuf;
}

int ble_gatts_count_cfg(const struct ble_gatt_svc_def *defs)
{
	return 0;
}

int ble_gatts_add_svcs(const struct ble_gatt_svc_def *svcs)
{
	uint16_t handle = 10;
	table = svcs;
	for (const struct ble_gatt_svc_def *svc = svcs; svc->type; svc++)
		for (const struct ble_gatt_chr_def *chr = svc->characteristics; chr->uuid; chr++)
			if (chr->val_handle)
				*chr->val_handle = handle += 3;
	return 0;
}

int os_msys_num_free(void)
{
	return 32;
}

int ble_hs_mbuf_to_flat(const struct os_mbuf *om_chain, void *flat, uint16_t max, uint16_t *len)
{
	*len = 1;
	return 0;
}

int os_mbuf_append(struct os_mbuf *om_chain, const void *data, uint16_t len)
{
	return 0;
}

void ble_gatts_chr_updated(uint16_t handle)
{
}

uint32_t batt_get_percent(void)
{
	return 50;
}

uint32_t epoch_from_civil(const struct civil *civil)
{
	return 0;
}

void rtc_write(uint32_t secs)
{
}

void hub_set_time(void)
{
}

void hands_set_time(void)
{
}

void notify_feed(const uint8_t *data, unsigned len)
{
}

void media_write(uint16_t chr, const uint8_t *data, unsigned len)
{
}

void weather_write(uint16_t chr, const uint8_t *data, unsigned len)
{
}

static void connect_phone(struct ble_gap_sec_state state)
{
	linked = true;
	security = state;
}

static void test_flags(void)
{
	unsigned count = 0;
	for (const struct ble_gatt_svc_def *svc = table; svc->type; svc++)
		for (const struct ble_gatt_chr_def *chr = svc->characteristics; chr->uuid; chr++) {
			if (!(chr->flags & BLE_GATT_CHR_F_NOTIFY))
				continue;
			count++;
			CHECK(chr->flags & (BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_WRITE_ENC));
			CHECK(chr->flags &
			      (BLE_GATT_CHR_F_READ_AUTHEN | BLE_GATT_CHR_F_WRITE_AUTHEN));
			if (chr->val_handle == &h_media || chr->val_handle == &h_notif_feedback)
				CHECK(!(chr->flags & BLE_GATT_CHR_F_READ));
		}
	CHECK(count == 6);
}

static void test_link(void)
{
	static const uint8_t jpeg[100];
	uint8_t command = 0;
	for (unsigned i = 0; i < 8; i++) {
		bool all = i == 7;
		connect_phone((struct ble_gap_sec_state){
			.encrypted = i & 1, .authenticated = i >> 1 & 1, .bonded = i >> 2 });
		bt_gatt_subscribe(CONN, h_media, true);
		bt_gatt_subscribe(CONN, h_screenshot, true);
		notified = 0;
		CHECK((bt_gatt_media_command(&command, 1) == 0) == all && notified == all);
		if (all)
			CHECK(notified_conn == CONN && notified_handle == h_media);

		notified = 0;
		bt_gatt_screenshot_send(jpeg, sizeof jpeg);
		bt_gatt_poll();
		CHECK(notified == (all ? 6 : 0) && !bt_gatt_is_screenshot_busy());
		bt_gatt_disconnected();
	}
}

static void test_disconnect(void)
{
	static const uint8_t jpeg[4000];
	const struct ble_gap_sec_state secure = { .encrypted = 1, .authenticated = 1, .bonded = 1 };
	struct ble_gatt_access_ctxt ctxt = { .op = BLE_GATT_ACCESS_OP_WRITE_CHR };
	uint8_t command = 0;
	connect_phone(secure);
	bt_gatt_subscribe(CONN, h_media, true);
	bt_gatt_subscribe(CONN, h_screenshot, true);
	CHECK(access(CONN, 0, &ctxt, (void *)CHR_SCREENSHOT_REQ) == 0);
	bt_gatt_screenshot_send(jpeg, sizeof jpeg);
	bt_gatt_poll();
	CHECK(bt_gatt_is_screenshot_busy());

	linked = false;
	bt_gatt_disconnected();
	CHECK(!bt_gatt_is_screenshot_busy());

	connect_phone(secure);
	notified = 0;
	CHECK(bt_gatt_media_command(&command, 1) != 0);
	bt_gatt_screenshot_send(jpeg, sizeof jpeg);
	CHECK(!bt_gatt_is_screenshot_busy());
	bt_gatt_poll();
	CHECK(notified == 0);
	bt_gatt_subscribe(CONN, h_screenshot, true);
	CHECK(!bt_gatt_take_screenshot_request());
	bt_gatt_disconnected();
}

int main(void)
{
	CHECK(bt_gatt_init() == 0);
	test_flags();
	test_link();
	test_disconnect();
	if (failures)
		return 1;
	puts("bt_gatt_test: ok");
	return 0;
}
