#ifndef BT_H
#define BT_H
#include <stdint.h>
#include <stdbool.h>

/* hci_cmd and bt_start return a negative errno code, or the controller's
 * HCI status when positive. bt_host_start, bt_store_clear, bt_gatt_init,
 * bt_console_init, bt_file_init and bt_gatt_media_command return NimBLE's
 * BLE_HS_* codes. */

#define BT_UART (board->bt.uart)

#define HCI_COMMAND 1
#define HCI_ACL     2
#define HCI_SCO     3
#define HCI_EVENT   4

#define HCI_EV_COMMAND_COMPLETE 0x0e
#define HCI_EV_COMMAND_STATUS   0x0f
#define HCI_EV_VENDOR           0xff

typedef void (*hci_packet_fn)(uint8_t type, const uint8_t *data, unsigned len);

void hci_reset_parser(void);
void hci_set_handler(hci_packet_fn fn);
void hci_poll(void);
/* True if there may be more packets. */
bool hci_poll_batch(unsigned max_packets);
void hci_rx_byte(uint8_t byte);
int hci_send(uint8_t type, const uint8_t *data, unsigned len) __attribute__((warn_unused_result));
int hci_cmd(uint16_t opcode, const void *param, uint8_t plen, uint8_t *rsp, unsigned *rsp_len,
	    uint32_t timeout_ms) __attribute__((warn_unused_result));
/* Answered by a vendor event instead, whose parameters go into rsp. */
int hci_vendor_cmd(uint16_t opcode, const void *param, uint8_t plen, uint8_t *rsp,
		   unsigned *rsp_len, uint32_t timeout_ms) __attribute__((warn_unused_result));
void hci_stats(uint32_t *packets, uint32_t *errors);

/* Packets without the H4 type byte, each whole: the link's poll hands
 * them to hci_rx_packet(). NULL goes back to the UART. */
struct hci_link {
	int (*send)(uint8_t type, const uint8_t *data, unsigned len);
	void (*poll)(void);
	/* Nothing waiting, and an interrupt wakes the watch for more. */
	bool (*idle)(void);
	/* Its interrupts so far, and those that brought nothing to read. */
	void (*wakes)(uint32_t *irqs, uint32_t *empty);
};

void hci_set_link(const struct hci_link *link);
bool hci_link_is_attached(void);
bool hci_link_is_idle(void);
void hci_link_wakes(uint32_t *irqs, uint32_t *empty);
void hci_rx_packet(uint8_t type, const uint8_t *data, unsigned len);
unsigned hci_get_bad_bytes(char *out, unsigned size);

struct bt_info {
	uint8_t hci_version, lmp_version;
	uint16_t hci_revision, manufacturer, lmp_subversion;
	uint8_t bdaddr[6];
	char name[32];
	uint32_t patch_ms, total_ms;
	const char *failed;
	int status;
	/* The driver starts the host itself once the chip is up. */
	bool host_later;
};

/* Whether the watch has a chip of this driver to start. */
bool bt_is_present(void);
int bt_start(const uint8_t *bdaddr, struct bt_info *info) __attribute__((warn_unused_result));
void bt_stop(void);
bool bt_is_running(void);
void bt_tx_activity(void);
/* A byte between packets that is the controller's own business, such
 * as a sleep handshake, and not the start of a packet. */
bool bt_link_byte(uint8_t byte);
void bt_lpm_poll(void);
uint32_t bt_lpm_get_next_ms(void);
bool bt_can_power_collapse(void);
void bt_power_collapse(bool down);

/* A chip whose driver is built next to bcm.c, which passes the calls
 * above on to it when the board names one. */
struct bt_driver {
	int (*start)(const uint8_t *bdaddr, struct bt_info *info);
	void (*stop)(void);
	bool (*is_running)(void);
	void (*tx_activity)(void);
	bool (*link_byte)(uint8_t byte);
	void (*lpm_poll)(void);
	uint32_t (*lpm_get_next_ms)(void);
	bool (*can_power_collapse)(void);
};

enum bt_host_state {
	BT_HOST_OFF,
	BT_HOST_STARTING,
	BT_HOST_ADVERTISING,
	BT_HOST_CONNECTED,
	BT_HOST_FAILED
};

/* Advertising while no phone is connected: fast for a while after the
 * host syncs or a link is lost, and while the screen is on. */
#define BT_ADV_FAST_SYNC_MS 120000
#define BT_ADV_FAST_LOST_MS 60000
/* Advertising intervals are in 0.625 ms units. */
#define BT_ADV_MS(ms) ((ms) * 8 / 5)

enum bt_adv_tier {
	BT_ADV_FAST,
	BT_ADV_SLOW,
	BT_ADV_IDLE,
	BT_ADV_FIXED
};

struct bt_adv {
	enum bt_adv_tier tier;
	uint16_t itvl_min, itvl_max;
	/* 0 for until something changes. */
	uint32_t duration_ms;
};

struct bt_transport_stats {
	uint32_t commands, events, acl_out, acl_in, dropped, tx_errors;
};

struct bt_status {
	enum bt_host_state state;
	bool synced, connected, encrypted, authenticated, bonded;
	uint8_t peer[6], peer_type;
	uint16_t interval, latency, timeout, mtu;
	unsigned bonds;
	uint8_t bond_addr[4][6], bond_type[4];
	uint32_t resets, next_ms;
	struct bt_adv adv;
	uint32_t adv_fast_ms;
	const char *store;
	struct bt_transport_stats transport;
};

int bt_host_start(void) __attribute__((warn_unused_result));
void bt_host_stop(void);
bool bt_host_is_running(void);
void bt_host_get_status(struct bt_status *status);
void bt_transport_log(void);

/* The connection parameters asked of the phone, in 1.25 ms and 10 ms
 * units; itvl_max 0 asks for nothing. */
struct bt_params {
	uint16_t itvl_min, itvl_max, latency, timeout;
};

void bt_host_set_params(const struct bt_params *params);
void bt_host_get_params(struct bt_params *params);
/* Off the wrist: advertising and the link at long intervals, and no
 * battery checks. */
void bt_host_set_low_power(bool on);
void bt_host_set_low_latency(bool enabled);
void bt_host_set_awake(bool awake);

/* A fixed_max other than 0 holds that interval whatever the state. */
struct bt_adv_input {
	bool awake, low_power;
	uint32_t fast_left_ms;
	uint16_t fixed_min, fixed_max;
};

struct bt_adv bt_adv_pick(const struct bt_adv_input *input);
/* An interval in ms in place of the tiers, or 0 and 0 for the tiers. */
void bt_host_set_adv_interval(uint16_t min_ms, uint16_t max_ms);
bool bt_host_is_connected(void);
void bt_host_disconnect(void);
/* The host had no key for the encryption the peer asked of this link. */
void bt_host_key_missing(uint16_t handle);
void bt_poll(void);
int32_t bt_get_passkey(void);
void bt_pairing_reply(bool accept);
uint32_t bt_get_idle_ms(void);

struct bt_kv {
	const char *name;
	int (*load)(const char *key, void *buf, unsigned len);
	int (*save)(const char *key, const void *buf, unsigned len);
};

const char *bt_get_kv_name(void);
int bt_addr_load(uint8_t addr[6]) __attribute__((warn_unused_result));
int bt_addr_get(uint8_t addr[6]) __attribute__((warn_unused_result));
/* The factory address as text from the bootloader's tree, for a board
 * with bt.addr_chosen; NULL for none. */
void bt_addr_from_tree(const char *text, unsigned len);
int bt_addr_save(const uint8_t addr[6]) __attribute__((warn_unused_result));

struct ble_npl_eventq;
void bt_npl_set_wait(void (*fn)(void));
unsigned bt_npl_run(struct ble_npl_eventq *evq, unsigned max);
uint32_t bt_npl_get_next_ms(void);
void bt_transport_attach(void);
void bt_transport_detach(void);
/* Until ACL packets went for limit_ms without any of them completing: 0
 * once they did, UINT32_MAX while none are waiting. */
uint32_t bt_transport_get_stall_left_ms(uint32_t limit_ms);
void bt_transport_get_stats(struct bt_transport_stats *stats);
void bt_store_init(void);
int bt_store_clear(void) __attribute__((warn_unused_result));
bool bt_store_has_bond(void);
bool bt_store_resolve(const uint8_t rpa[6], uint8_t *type, uint8_t addr[6]);
int bt_gatt_init(void) __attribute__((warn_unused_result));
void bt_gatt_battery_check(void);
void bt_gatt_subscribe(uint16_t conn, uint16_t attr, bool enabled);
void bt_gatt_disconnected(void);
void bt_gatt_poll(void);
int bt_gatt_media_command(const uint8_t *value, unsigned len);
bool bt_gatt_take_screenshot_request(void) __attribute__((warn_unused_result));
void bt_gatt_screenshot_send(const uint8_t *data, uint32_t len);
bool bt_gatt_is_screenshot_busy(void);
bool bt_gatt_is_busy(void);
bool bt_gatt_is_active(void);
uint32_t bt_gatt_get_next_ms(void);
int bt_console_init(void) __attribute__((warn_unused_result));
void bt_console_set_subscribed(uint16_t attr, bool enabled);
void bt_console_disconnected(void);
void bt_console_poll(void);
bool bt_console_is_active(void);
bool bt_console_is_busy(void);
int bt_file_init(void) __attribute__((warn_unused_result));
void bt_file_set_subscribed(uint16_t attr, bool enabled);
void bt_file_disconnected(void);
void bt_file_poll(void);
bool bt_file_is_active(void);
#ifdef H_BLE_UUID_
extern const ble_uuid128_t bt_asteroid_adv_uuid;
#endif
#endif
