/* The GATT services asteroid-btsyncd exposes and AsteroidOSSync talks to:
 * vendor services on the base xxxxxxxx-0000-0000-0000-00a57e401d05 plus
 * the standard Battery service, with btsyncd's properties (writes and
 * reads need an authenticated, encrypted link). Media and weather writes
 * go to their modules; a screenshot goes out on 6002 as btsyncd sends it:
 * the size as a little-endian 32-bit notification, then the JPEG file in
 * notifications as large as the MTU allows, paced by the free mbufs from
 * bt_poll. */
#include <string.h>
#include "asteroid.h"
#include "board/drivers.h"
#include "sensors/hub.h"
#include "host/ble_hs.h"
#include "bt.h"
#include "gatt.h"
#include "civil.h"
#include "notify/notify.h"
#include "media/media.h"
#include "weather/weather.h"

#define UUID16(n) (&((const ble_uuid16_t)BLE_UUID16_INIT(n)).u)

#define CHR_TIME_SET        0x5001
#define CHR_SCREENSHOT_REQ  0x6001
#define CHR_SCREENSHOT_DATA 0x6002
#define CHR_MEDIA_COMMANDS  0x7005
#define CHR_NOTIF_UPDATE    0x9001
#define CHR_NOTIF_FEEDBACK  0x9002
#define CHR_BATTERY_LEVEL   0x2a19

#define MSYS_RESERVE 12
/* One takes up to 4 of the 32 mbufs. */
#define SHOT_PER_POLL 4

const ble_uuid128_t bt_asteroid_adv_uuid = ASTEROID_UUID(0x0000);

static uint16_t h_time, h_screenshot, h_media, h_weather_city, h_notif_feedback, h_battery;
static uint8_t battery_sent = 0xff;
static uint8_t payload[1024];
static uint16_t sub_conn = BLE_HS_CONN_HANDLE_NONE;
static bool sub_media, sub_screenshot, shot_request, shot_header;
static const uint8_t *shot;
static uint32_t shot_len, shot_off;
static uint8_t shot_value[MYNEWT_VAL(BLE_ATT_PREFERRED_MTU) - 3];
static unsigned shot_value_len;

#define STALL_MS 2000
/* Changing the interval takes several connection events. */
#define LOW_LATENCY_MS 5000
static uint32_t activity_t;
static bool low_latency;

static uint8_t battery_percent(void)
{
	uint32_t percent = batt_get_percent();
	return (uint8_t)(percent > 100 ? 100 : percent);
}

static void log_payload(const char *what, const uint8_t *p, unsigned n)
{
	char text[97];
	log_printf("bt: %s, %u bytes\n", what, n);
	for (unsigned off = 0; off < n; off += sizeof text - 1) {
		unsigned k = n - off < sizeof text - 1 ? n - off : sizeof text - 1;
		for (unsigned i = 0; i < k; i++)
			text[i] = p[off + i] >= 0x20 && p[off + i] < 0x7f ? (char)p[off + i] : '.';
		text[k] = 0;
		log_printf("bt:   %s\n", text);
	}
}

static int set_time(const uint8_t *p, unsigned n)
{
	if (n < 6)
		return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
	struct civil c = { 1900u + p[0], 1u + p[1], p[2], 0, p[3], p[4], p[5] };
	if (c.month > 12 || !c.day || c.day > 31 || c.hour > 23 || c.minute > 59 || c.second > 60)
		return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
	uint32_t secs = epoch_from_civil(&c);
	rtc_write(secs);
	hub_set_time();
	hands_set_time();
	log_printf("bt: time set to %04lu-%02lu-%02lu %02lu:%02lu:%02lu (rtc %lu)\n", c.year,
		   c.month, c.day, c.hour, c.minute, c.second, secs);
	return 0;
}

static int access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	uint16_t id = (uint16_t)(uintptr_t)arg;
	if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
		if (id == CHR_BATTERY_LEVEL) {
			uint8_t percent = battery_percent();
			battery_sent = percent;
			return os_mbuf_append(ctxt->om, &percent, 1) ?
				       BLE_ATT_ERR_INSUFFICIENT_RES :
				       0;
		}
		if (id == CHR_SCREENSHOT_DATA)
			return os_mbuf_append(ctxt->om, shot_value, shot_value_len) ?
				       BLE_ATT_ERR_INSUFFICIENT_RES :
				       0;
		return BLE_ATT_ERR_READ_NOT_PERMITTED;
	}
	if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
		return BLE_ATT_ERR_UNLIKELY;
	uint16_t n = 0;
	if (ble_hs_mbuf_to_flat(ctxt->om, payload, sizeof payload, &n))
		return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
	if (id == CHR_TIME_SET)
		return set_time(payload, n);
	if (id == CHR_NOTIF_UPDATE) {
		notify_feed(payload, n);
		return 0;
	}
	if (id >= 0x7001 && id <= 0x7006)
		media_write(id, payload, n);
	else if (id >= 0x8001 && id <= 0x8004)
		weather_write(id, payload, n);
	else if (id == CHR_SCREENSHOT_REQ)
		shot_request = true;
	else
		log_payload("write", payload, n);
	return 0;
}

#define CHR(n, f, h)           \
	{ .uuid = UUID128(n),  \
	  .access_cb = access, \
	  .arg = (void *)(n),  \
	  .flags = (f),        \
	  .val_handle = (h) }

static const struct ble_gatt_svc_def services[] = {
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID128(0x5071),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				CHR(CHR_TIME_SET, AUTH_WRITE | BLE_GATT_CHR_F_NOTIFY, &h_time),
				{ 0 },
			},
	},
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID128(0x6071),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				CHR(CHR_SCREENSHOT_REQ, AUTH_WRITE, NULL),
				CHR(CHR_SCREENSHOT_DATA, AUTH_READ | BLE_GATT_CHR_F_NOTIFY,
				    &h_screenshot),
				{ 0 },
			},
	},
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID128(0x7071),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				CHR(0x7001, AUTH_WRITE, NULL),
				CHR(0x7002, AUTH_WRITE, NULL),
				CHR(0x7003, AUTH_WRITE, NULL),
				CHR(0x7004, AUTH_WRITE, NULL),
				CHR(CHR_MEDIA_COMMANDS, AUTH_NOTIFY, &h_media),
				CHR(0x7006, AUTH_WRITE, NULL),
				{ 0 },
			},
	},
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID128(0x8071),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				CHR(0x8001, AUTH_WRITE | BLE_GATT_CHR_F_NOTIFY, &h_weather_city),
				CHR(0x8002, AUTH_WRITE, NULL),
				CHR(0x8004, AUTH_WRITE, NULL),
				CHR(0x8003, AUTH_WRITE, NULL),
				{ 0 },
			},
	},
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID128(0x9071),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				CHR(CHR_NOTIF_UPDATE, AUTH_WRITE, NULL),
				CHR(CHR_NOTIF_FEEDBACK, AUTH_NOTIFY, &h_notif_feedback),
				{ 0 },
			},
	},
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID16(0x180f),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				{
					.uuid = UUID16(CHR_BATTERY_LEVEL),
					.access_cb = access,
					.arg = (void *)CHR_BATTERY_LEVEL,
					.flags = AUTH_READ | BLE_GATT_CHR_F_NOTIFY,
					.val_handle = &h_battery,
				},
				{ 0 },
			},
	},
	{ 0 },
};

int bt_gatt_init(void)
{
	int ret = ble_gatts_count_cfg(services);
	if (!ret)
		ret = ble_gatts_add_svcs(services);
	if (!ret)
		ret = bt_console_init();
	return ret ? ret : bt_file_init();
}

void bt_gatt_battery_check(void)
{
	uint8_t percent = battery_percent();
	if (percent != battery_sent) {
		battery_sent = percent;
		ble_gatts_chr_updated(h_battery);
	}
}

bool bt_gatt_is_link_secure(uint16_t conn)
{
	struct ble_gap_conn_desc desc;
	return !ble_gap_conn_find(conn, &desc) && desc.sec_state.encrypted &&
	       desc.sec_state.authenticated && desc.sec_state.bonded;
}

/* NimBLE checks neither the link nor the subscription for these. */
int bt_gatt_notify(uint16_t handle, const void *data, unsigned len)
{
	if (!bt_gatt_is_link_secure(sub_conn))
		return BLE_HS_EAUTHEN;
	struct os_mbuf *mbuf = ble_hs_mbuf_from_flat(data, (uint16_t)len);
	return mbuf ? ble_gatts_notify_custom(sub_conn, handle, mbuf) : BLE_HS_ENOMEM;
}

unsigned bt_gatt_get_value_max(void)
{
	unsigned mtu = ble_att_mtu(sub_conn), len = mtu > 3 ? mtu - 3 : 0;
	return len < BT_GATT_VALUE_MAX ? len : BT_GATT_VALUE_MAX;
}

void bt_gatt_note_activity(void)
{
	activity_t = time_ms();
	low_latency = true;
}

int bt_gatt_send(uint16_t handle, const void *data, unsigned len)
{
	if (os_msys_num_free() <= MSYS_RESERVE)
		return BLE_HS_ENOMEM;
	int ret = bt_gatt_notify(handle, data, len);
	if (!ret)
		bt_gatt_note_activity();
	return ret;
}

static void shot_abort(void)
{
	if (shot)
		log_printf("bt: screenshot aborted at %lu of %lu bytes\n", shot_off, shot_len);
	shot = NULL;
}

void bt_gatt_subscribe(uint16_t conn, uint16_t attr, bool enabled)
{
	sub_conn = conn;
	if (attr == h_media)
		sub_media = enabled;
	if (attr == h_screenshot) {
		sub_screenshot = enabled;
		if (!enabled)
			shot_abort();
	}
	bt_console_set_subscribed(attr, enabled);
	bt_file_set_subscribed(attr, enabled);
}

void bt_gatt_disconnected(void)
{
	sub_conn = BLE_HS_CONN_HANDLE_NONE;
	sub_media = sub_screenshot = shot_request = shot_header = false;
	shot_abort();
	bt_console_disconnected();
	bt_file_disconnected();
	low_latency = false;
	bt_host_set_low_latency(false);
}

int bt_gatt_media_command(const uint8_t *v, unsigned n)
{
	return sub_media ? bt_gatt_notify(h_media, v, n) : BLE_HS_ENOTCONN;
}

bool bt_gatt_take_screenshot_request(void)
{
	bool r = shot_request && sub_screenshot;
	if (shot_request && !sub_screenshot)
		log_printf("bt: screenshot requested, 6002 not subscribed\n");
	shot_request = false;
	return r;
}

void bt_gatt_screenshot_send(const uint8_t *p, uint32_t n)
{
	if (!sub_screenshot)
		return;
	if (!p || !n) {
		shot_value[0] = '0';
		shot_value_len = 1;
		bt_gatt_notify(h_screenshot, shot_value, 1);
		return;
	}
	shot = p;
	shot_len = n;
	shot_off = 0;
	shot_header = true;
}

bool bt_gatt_is_screenshot_busy(void)
{
	return shot != NULL;
}

void bt_gatt_poll(void)
{
	for (unsigned i = 0; shot && i < SHOT_PER_POLL && os_msys_num_free() > MSYS_RESERVE; i++) {
		unsigned mtu = ble_att_mtu(sub_conn), left = shot_len - shot_off;
		unsigned size = mtu > 3 ? mtu - 3 : 0;
		if (size > sizeof shot_value)
			size = sizeof shot_value;
		if (size > left)
			size = left;
		if (shot_header) {
			for (size = 0; size < 4; size++)
				shot_value[size] = (uint8_t)(shot_len >> (8 * size));
		} else {
			memcpy(shot_value, shot + shot_off, size);
		}
		shot_value_len = size;
		int ret = size ? bt_gatt_notify(h_screenshot, shot_value, size) : BLE_HS_ENOTCONN;
		if (ret == BLE_HS_ENOMEM)
			break;
		if (ret) {
			log_printf("bt: screenshot notify failed: %d\n", ret);
			shot = NULL;
			break;
		}
		if (shot_header)
			shot_header = false;
		else if ((shot_off += size) == shot_len) {
			log_printf("bt: screenshot sent, %lu bytes\n", shot_len);
			shot = NULL;
		}
	}
	bt_console_poll();
	bt_file_poll();
	if (time_ms() - activity_t >= LOW_LATENCY_MS)
		low_latency = false;
	bt_host_set_low_latency(low_latency);
}

bool bt_gatt_is_active(void)
{
	return bt_console_is_active() || bt_file_is_active();
}

uint32_t bt_gatt_get_next_ms(void)
{
	return low_latency ? ms_left(activity_t, LOW_LATENCY_MS, time_ms()) : UINT32_MAX;
}

bool bt_gatt_is_busy(void)
{
	return (bt_console_is_busy() || bt_file_is_active()) && time_ms() - activity_t < STALL_MS;
}
