/* The console service. d001 takes terminal input, d002 notifies the output.
 * d003 runs a single command and notifies an EXEC_ result after its output.
 * Callbacks only store data, bt_console_poll() handles it on the main loop. */
#include <string.h>
#include "asteroid.h"
#include "console/console.h"
#include "bt.h"
#include "gatt.h"

#define CHR_INPUT  0xd001
#define CHR_OUTPUT 0xd002
#define CHR_EXEC   0xd003

#define EXEC_DONE 0
/* Another command is running. */
#define EXEC_REFUSED 1

#define RX_SIZE        256
#define TX_SIZE        2048
#define LINE_SIZE      128
#define SENDS_PER_POLL 8
/* The longest reply to a typed byte: a new line, "busy" and the prompt. */
#define ECHO_MAX 10
#define DRAIN_MS 2000

enum exec_state {
	EXEC_NONE,
	EXEC_ASKED,
	EXEC_RUNNING,
	EXEC_ENDED
};

static uint16_t output_handle, exec_handle;
static bool output_subscribed, exec_subscribed;
static bool attached, polling, blocked;

static char rx_data[RX_SIZE];
static unsigned rx_len;
static char tx_data[TX_SIZE];
static unsigned tx_head, tx_count;

static enum exec_state exec_state;
static uint8_t exec_result;
static char exec_line[LINE_SIZE];

/* Runs from the main loop, so bt_poll() does not reenter NimBLE. */
static bool drain(void)
{
	uint32_t start_t = time_ms();
	while (output_subscribed && tx_count == TX_SIZE) {
		if (polling || blocked)
			return false;
		if (time_ms() - start_t > DRAIN_MS) {
			blocked = true;
			return false;
		}
		wdt_feed();
		bt_poll();
	}
	return output_subscribed;
}

static void put(const char *text, size_t len, void *ctx)
{
	while (len && drain()) {
		unsigned tail = (tx_head + tx_count) % TX_SIZE, part = TX_SIZE - tx_count;
		if (part > TX_SIZE - tail)
			part = TX_SIZE - tail;
		if (part > len)
			part = (unsigned)len;
		memcpy(tx_data + tail, text, part);
		tx_count += part;
		text += part;
		len -= part;
	}
}

static size_t get_room(void *ctx)
{
	return output_subscribed ? TX_SIZE - tx_count : 0;
}

static void exec_done(void *ctx)
{
	exec_result = EXEC_DONE;
	exec_state = EXEC_ENDED;
}

static int access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	uint16_t len = 0;
	if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
		return BLE_ATT_ERR_READ_NOT_PERMITTED;
	if (!bt_gatt_is_link_secure(conn))
		return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
	if (!output_subscribed)
		return BLE_ATT_ERR_CCCD_IMPORER_CONF;
	if ((uintptr_t)arg == CHR_INPUT) {
		if (ble_hs_mbuf_to_flat(ctxt->om, rx_data + rx_len, (uint16_t)(RX_SIZE - rx_len),
					&len))
			return BLE_ATT_ERR_INSUFFICIENT_RES;
		rx_len += len;
	} else {
		if (!exec_subscribed)
			return BLE_ATT_ERR_CCCD_IMPORER_CONF;
		if (exec_state != EXEC_NONE)
			return BLE_ATT_ERR_PROC_IN_PROGRESS;
		if (ble_hs_mbuf_to_flat(ctxt->om, exec_line, LINE_SIZE - 1, &len))
			return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
		exec_line[len] = 0;
		exec_state = EXEC_ASKED;
	}
	bt_gatt_note_activity();
	return 0;
}

static const struct ble_gatt_svc_def services[] = {
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = UUID128(0xd071),
		.characteristics =
			(const struct ble_gatt_chr_def[]){
				{
					.uuid = UUID128(CHR_INPUT),
					.access_cb = access,
					.arg = (void *)CHR_INPUT,
					.flags = AUTH_WRITE,
				},
				{
					.uuid = UUID128(CHR_OUTPUT),
					.access_cb = access,
					.flags = AUTH_NOTIFY,
					.val_handle = &output_handle,
				},
				{
					.uuid = UUID128(CHR_EXEC),
					.access_cb = access,
					.arg = (void *)CHR_EXEC,
					.flags = AUTH_WRITE | AUTH_NOTIFY,
					.val_handle = &exec_handle,
				},
				{ 0 },
			},
	},
	{ 0 },
};

int bt_console_init(void)
{
	int ret = ble_gatts_count_cfg(services);
	return ret ? ret : ble_gatts_add_svcs(services);
}

static void close_session(void)
{
	if (attached)
		console_detach(put, NULL);
	if (exec_state == EXEC_RUNNING)
		console_cancel(&exec_state);
	attached = blocked = false;
	exec_state = EXEC_NONE;
	rx_len = tx_head = tx_count = 0;
}

void bt_console_set_subscribed(uint16_t attr, bool enabled)
{
	if (attr == exec_handle)
		exec_subscribed = enabled;
	if (attr != output_handle)
		return;
	output_subscribed = enabled;
	if (!enabled)
		close_session();
}

void bt_console_disconnected(void)
{
	output_subscribed = exec_subscribed = false;
	close_session();
}

static bool notify(uint16_t handle, const void *data, unsigned len)
{
	int ret = bt_gatt_send(handle, data, len);
	if (ret && ret != BLE_HS_ENOMEM) {
		log_printf("bt: console notify failed: %d\n", ret);
		close_session();
	}
	return !ret;
}

static void feed_input(void)
{
	unsigned part = (TX_SIZE - tx_count) / ECHO_MAX;
	if (!rx_len || !part)
		return;
	if (!attached) {
		attached = true;
		console_attach(put, get_room, NULL, true);
		part--;
	}
	if (part > rx_len)
		part = rx_len;
	console_input(rx_data, part);
	rx_len -= part;
	memmove(rx_data, rx_data + part, rx_len);
}

static void start_exec(void)
{
	if (exec_state != EXEC_ASKED)
		return;
	exec_state = EXEC_RUNNING;
	if (!console_exec(exec_line, put, get_room, &exec_state, exec_done)) {
		exec_result = EXEC_REFUSED;
		exec_state = EXEC_ENDED;
	}
}

static void send_output(void)
{
	for (unsigned i = 0; tx_count && i < SENDS_PER_POLL; i++) {
		char value[BT_GATT_VALUE_MAX];
		unsigned len = bt_gatt_get_value_max();
		if (len > tx_count)
			len = tx_count;
		for (unsigned k = 0; k < len; k++)
			value[k] = tx_data[(tx_head + k) % TX_SIZE];
		if (!len || !notify(output_handle, value, len))
			return;
		tx_head = (tx_head + len) % TX_SIZE;
		tx_count -= len;
		blocked = false;
	}
	if (exec_state == EXEC_ENDED && !tx_count && notify(exec_handle, &exec_result, 1))
		exec_state = EXEC_NONE;
}

void bt_console_poll(void)
{
	if (!output_subscribed || polling)
		return;
	polling = true;
	feed_input();
	start_exec();
	send_output();
	polling = false;
}

bool bt_console_is_active(void)
{
	return attached || exec_state != EXEC_NONE;
}

bool bt_console_is_busy(void)
{
	return rx_len || tx_count || exec_state != EXEC_NONE || (attached && console_is_busy());
}
