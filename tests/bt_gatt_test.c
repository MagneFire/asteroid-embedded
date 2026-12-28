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
static uint16_t att_mtu = 256;
static int notify_error, mbufs_free = 32;
static uint8_t sent[1024];
static unsigned sent_len, longest;
static const uint8_t *flat_data;
static unsigned flat_len;
static uint32_t now;
static bool console_subscribed, console_busy, console_active, file_active, fast;
static unsigned console_polls;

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
	if (notify_error)
		return notify_error;
	if (sent_len + flat_len <= sizeof sent)
		memcpy(sent + sent_len, flat_data, flat_len);
	sent_len += flat_len;
	if (flat_len > longest)
		longest = flat_len;
	notified++;
	notified_conn = handle;
	notified_handle = att_handle;
	return 0;
}

struct os_mbuf *ble_hs_mbuf_from_flat(const void *buf, uint16_t len)
{
	static struct os_mbuf mbuf;
	flat_data = buf;
	flat_len = len;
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
	return mbufs_free;
}

uint16_t ble_att_mtu(uint16_t handle)
{
	return att_mtu;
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

uint32_t time_ms(void)
{
	return now;
}

int bt_console_init(void)
{
	return 0;
}

void bt_console_set_subscribed(uint16_t attr, bool enabled)
{
	console_subscribed = enabled;
}

void bt_console_disconnected(void)
{
	console_subscribed = false;
}

void bt_console_poll(void)
{
	console_polls++;
}

bool bt_console_is_busy(void)
{
	return console_busy;
}

bool bt_console_is_active(void)
{
	return console_active;
}

int bt_file_init(void)
{
	return 0;
}

void bt_file_set_subscribed(uint16_t attr, bool enabled)
{
}

void bt_file_disconnected(void)
{
}

void bt_file_poll(void)
{
}

bool bt_file_is_active(void)
{
	return file_active;
}

void bt_host_set_low_latency(bool enabled)
{
	fast = enabled;
}

static void connect_phone(struct ble_gap_sec_state state)
{
	linked = true;
	security = state;
}

static const struct ble_gap_sec_state secure = { .encrypted = 1, .authenticated = 1, .bonded = 1 };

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
		CHECK(notified == (all ? 2 : 0) && !bt_gatt_is_screenshot_busy());
		bt_gatt_disconnected();
	}
}

/* The length is sent alone, as Sync takes a notification of 4 bytes for it. */
static void test_screenshot(void)
{
	static const struct {
		uint16_t mtu;
		unsigned size, piece;
	} cases[] = { { 23, 101, 20 },   { 100, 291, 97 }, { 256, 800, 253 },
		      { 512, 800, 253 }, { 256, 4, 4 },    { 256, 257, 253 } };

	static uint8_t jpeg[800];

	for (unsigned i = 0; i < sizeof jpeg; i++)
		jpeg[i] = (uint8_t)(i * 7 + i / 256);
	connect_phone(secure);
	bt_gatt_subscribe(CONN, h_screenshot, true);
	for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
		unsigned size = cases[i].size;
		unsigned pieces = (size + cases[i].piece - 1) / cases[i].piece;
		att_mtu = cases[i].mtu;
		notified = sent_len = longest = 0;
		bt_gatt_screenshot_send(jpeg, size);

		notify_error = BLE_HS_ENOMEM;
		bt_gatt_poll();
		notify_error = 0;
		mbufs_free = MSYS_RESERVE;
		bt_gatt_poll();
		CHECK(notified == 0 && bt_gatt_is_screenshot_busy());
		mbufs_free = 32;

		for (unsigned polls = 0; bt_gatt_is_screenshot_busy() && polls < 10; polls++) {
			unsigned before = notified;
			bt_gatt_poll();
			CHECK(notified - before <= SHOT_PER_POLL);
		}
		CHECK(notified_handle == h_screenshot && !memcmp(sent, &size, 4));
		CHECK(notified == 1 + pieces && sent_len == 4 + size);
		CHECK(!memcmp(sent + 4, jpeg, size) && longest == cases[i].piece);
	}
	att_mtu = 256;
	bt_gatt_disconnected();
}

static void test_disconnect(void)
{
	static const uint8_t jpeg[4000];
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

static void test_computer(void)
{
	static const uint8_t value[BT_GATT_VALUE_MAX];
	connect_phone(secure);
	bt_gatt_subscribe(CONN, 99, true);
	CHECK(console_subscribed);
	att_mtu = 256;
	CHECK(bt_gatt_get_value_max() == BT_GATT_VALUE_MAX);
	att_mtu = 185;
	CHECK(bt_gatt_get_value_max() == 182);
	att_mtu = 0;
	CHECK(bt_gatt_get_value_max() == 0);
	att_mtu = 256;

	notified = 0;
	mbufs_free = MSYS_RESERVE;
	CHECK(bt_gatt_send(99, value, sizeof value) == BLE_HS_ENOMEM && !notified);
	mbufs_free = 32;
	now = 100000;
	CHECK(!bt_gatt_is_busy());
	console_busy = true;
	CHECK(!bt_gatt_is_busy());
	CHECK(bt_gatt_send(99, value, sizeof value) == 0 && notified == 1);
	CHECK(notified_handle == 99 && bt_gatt_is_busy());
	now += STALL_MS;
	CHECK(!bt_gatt_is_busy());
	bt_gatt_note_activity();
	CHECK(bt_gatt_is_busy());
	console_busy = false;
	CHECK(!bt_gatt_is_busy());

	security.bonded = 0;
	CHECK(bt_gatt_send(99, value, 1) == BLE_HS_EAUTHEN && notified == 1);
	unsigned before = console_polls;
	bt_gatt_poll();
	CHECK(console_polls == before + 1);
	bt_gatt_disconnected();
	CHECK(!console_subscribed);

	console_active = true;
	CHECK(bt_gatt_is_active());
	console_active = false;
	CHECK(!bt_gatt_is_active());
	file_active = true;
	now += STALL_MS;
	CHECK(bt_gatt_is_active() && !bt_gatt_is_busy());
	bt_gatt_note_activity();
	CHECK(bt_gatt_is_busy());
	file_active = low_latency = false;
}

static void test_low_latency(void)
{
	connect_phone(secure);
	bt_gatt_subscribe(CONN, 99, true);
	bt_gatt_poll();
	CHECK(!fast && bt_gatt_get_next_ms() == UINT32_MAX);
	bt_gatt_note_activity();
	CHECK(!fast);
	bt_gatt_poll();
	CHECK(fast && bt_gatt_get_next_ms() == LOW_LATENCY_MS);
	now += LOW_LATENCY_MS - 1;
	bt_gatt_poll();
	CHECK(fast && bt_gatt_get_next_ms() == 1);
	bt_gatt_note_activity();
	now += 1;
	bt_gatt_poll();
	CHECK(fast);
	now += LOW_LATENCY_MS;
	CHECK(bt_gatt_get_next_ms() <= 1);
	bt_gatt_poll();
	CHECK(!fast && bt_gatt_get_next_ms() == UINT32_MAX);

	bt_gatt_note_activity();
	bt_gatt_poll();
	CHECK(fast);
	bt_gatt_disconnected();
	CHECK(!fast && bt_gatt_get_next_ms() == UINT32_MAX);
}

int main(void)
{
	CHECK(bt_gatt_init() == 0);
	test_flags();
	test_link();
	test_screenshot();
	test_disconnect();
	test_computer();
	test_low_latency();
	if (failures)
		return 1;
	puts("bt_gatt_test: ok");
	return 0;
}
