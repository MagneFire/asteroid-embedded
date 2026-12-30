/* Qualcomm WCN3988 Bluetooth on a UART with RTS and CTS. Power is a buck
 * of the PMIC and two enable lines. The chip starts at 115200 and is told
 * the fast rate with a vendor command, answered at the new rate. Then it
 * is sent a patch and its settings (NVM), in segments of one vendor
 * command each. The settings switch on in-band sleep: each direction of
 * the UART sleeps on its own, with single bytes between packets. A side
 * says when it stops sending, and before it sends again says wake up and
 * waits for the answer. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "lib/bytes.h"
#include "storage/firmware.h"
#include "bt.h"
#include "qca.h"

#define BAUD_BOOT      115200
#define BAUD_FAST      3000000
#define BAUD_FAST_CODE 0x0e
#define SMPS_LOAD_MA   10
#define TIMEOUT_MS     2000

#define HCI_RESET              0x0c03
#define HCI_READ_LOCAL_NAME    0x0c14
#define HCI_READ_LOCAL_VERSION 0x1001
#define HCI_READ_BD_ADDR       0x1009
#define QCA_PATCH_COMMAND      0xfc00
#define QCA_SET_BAUD           0xfc48

#define PATCH_READ_VERSION 0x19
#define PATCH_SEND_SEGMENT 0x1e
#define REPLY_VERSION      0x02
#define REPLY_SEGMENT      0x04
#define VERSION_LEN        14
#define SEGMENT_MAX        243

#define TLV_HEADER          4
#define TLV_PATCH           1
#define TLV_NVM             2
#define TLV_NESTED          4
#define DOWNLOAD_SKIP_EVENT BIT(0)
#define DOWNLOAD_MODE_MAX   3

#define TAG_HEADER      12
#define TAG_BD_ADDR     2
#define TAG_UART        17
#define TAG_DEEP_SLEEP  27
#define UART_IBS        BIT(7)
#define DEEP_SLEEP_IDLE BIT(0)

#define IBS_WAKE_ACK 0xfc
#define IBS_WAKE_IND 0xfd
#define IBS_SLEEP    0xfe
#define WAKE_WAIT_MS 100
#define WAKE_TRIES   5
#define TX_IDLE_MS   1000

static bool running, ibs_enabled;
static bool tx_awake, chip_awake;
static uint32_t tx_t;
static uint32_t wake_failures;
static unsigned vendor_events;
static uint8_t nvm_file[8192];

int qca_patch_parse(const uint8_t header[QCA_PATCH_HEADER], struct qca_patch *patch)
{
	uint32_t type_len = le32(header);
	patch->size = (type_len >> 8) + TLV_HEADER;
	patch->download_mode = header[14];
	patch->product = le16(header + 16);
	patch->rom_build = le16(header + 18);
	patch->version = le16(header + 20);
	if ((type_len & 0xff) != TLV_PATCH || patch->size <= QCA_PATCH_HEADER ||
	    patch->download_mode > DOWNLOAD_MODE_MAX)
		return -EINVAL;
	return 0;
}

int qca_nvm_set_params(uint8_t *nvm, uint32_t size, const uint8_t *bdaddr)
{
	if (size < TLV_HEADER || (le32(nvm) >> 8) != size - TLV_HEADER)
		return -EINVAL;
	uint32_t offset = 0, end = size;
	/* Only the first of several sets is the one with these tags. */
	if (nvm[0] == TLV_NESTED) {
		offset = TLV_HEADER;
		if (size - offset < TLV_HEADER ||
		    (le32(nvm + offset) >> 8) > size - offset - TLV_HEADER)
			return -EINVAL;
		end = offset + TLV_HEADER + (le32(nvm + offset) >> 8);
	}
	if (nvm[offset] != TLV_NVM)
		return -EINVAL;
	offset += TLV_HEADER;
	bool uart_set = false, addr_set = !bdaddr;
	while (end - offset >= TAG_HEADER) {
		uint16_t tag = le16(nvm + offset), len = le16(nvm + offset + 2);
		offset += TAG_HEADER;
		if (len > end - offset)
			return -EINVAL;
		uint8_t *data = nvm + offset;
		offset += len;
		if (tag == TAG_BD_ADDR && bdaddr) {
			if (len != 6)
				return -EINVAL;
			for (unsigned i = 0; i < 6; i++)
				data[i] = bdaddr[5 - i];
			addr_set = true;
		} else if (tag == TAG_UART) {
			if (len < 3)
				return -EINVAL;
			data[0] |= UART_IBS;
			data[2] = BAUD_FAST_CODE;
			uart_set = true;
		} else if (tag == TAG_DEEP_SLEEP) {
			if (!len)
				return -EINVAL;
			data[0] |= DEEP_SLEEP_IDLE;
		}
	}
	return uart_set && addr_set ? 0 : -EINVAL;
}

static void sleep_ms(uint32_t duration_ms)
{
	for (uint32_t start_t = time_ms(); time_ms() - start_t < duration_ms;)
		wdt_feed();
}

static void send_link_byte(uint8_t byte)
{
	uart_write(BT_UART, &byte, 1);
}

static bool qca_link_byte(uint8_t byte)
{
	switch (byte) {
	case IBS_SLEEP:
		chip_awake = false;
		return true;
	case IBS_WAKE_IND:
		chip_awake = true;
		send_link_byte(IBS_WAKE_ACK);
		return true;
	case IBS_WAKE_ACK:
		tx_awake = true;
		return true;
	default:
		return false;
	}
}

static void qca_tx_activity(void)
{
	if (ibs_enabled && !tx_awake) {
		for (unsigned attempt = 0; attempt < WAKE_TRIES && !tx_awake; attempt++) {
			send_link_byte(IBS_WAKE_IND);
			for (uint32_t start_t = time_ms();
			     !tx_awake && time_ms() - start_t < WAKE_WAIT_MS;) {
				uint8_t byte;
				wdt_feed();
				if (uart_read(BT_UART, &byte, 1))
					hci_rx_byte(byte);
			}
		}
		if (!tx_awake) {
			log_printf("bt: the chip did not wake, %lu times so far\n",
				   ++wake_failures);
			tx_awake = true;
		}
	}
	tx_t = time_ms();
}

static void qca_lpm_poll(void)
{
	if (ibs_enabled && tx_awake && time_ms() - tx_t >= TX_IDLE_MS && uart_is_idle(BT_UART)) {
		tx_awake = false;
		send_link_byte(IBS_SLEEP);
	}
}

static uint32_t qca_lpm_get_next_ms(void)
{
	if (!ibs_enabled || !tx_awake)
		return UINT32_MAX;
	uint32_t idle_ms = time_ms() - tx_t;
	return idle_ms >= TX_IDLE_MS ? 1 : TX_IDLE_MS - idle_ms;
}

static bool qca_can_power_collapse(void)
{
	return !running || (ibs_enabled && !tx_awake && !chip_awake && uart_is_idle(BT_UART));
}

static bool qca_is_running(void)
{
	return running;
}

static void raise_line(unsigned gpio)
{
	gpio_set(gpio, 0);
	gpio_config(gpio, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	sleep_ms(50);
	gpio_set(gpio, 1);
	sleep_ms(50);
}

static void power_up(void)
{
	if (board->bt.smps && rpm_smps_enable(board->bt.smps, board->bt.smps_uv, SMPS_LOAD_MA))
		log_printf("bt: s%u on not acknowledged\n", board->bt.smps);
	raise_line(board->bt.reg_on);
	raise_line(board->bt.core_on);
}

static void power_down(void)
{
	gpio_set(board->bt.reg_on, 0);
	sleep_ms(100);
	gpio_set(board->bt.core_on, 0);
	sleep_ms(100);
	if (board->bt.smps && rpm_smps_disable(board->bt.smps))
		log_printf("bt: s%u off not acknowledged\n", board->bt.smps);
}

static void qca_stop(void)
{
	if (!running)
		return;
	wake_pin_falling(board->bt.mpm, false);
	uart_stop(BT_UART);
	power_down();
	running = ibs_enabled = false;
}

static void log_packet(uint8_t type, const uint8_t *data, unsigned len)
{
	if (type == HCI_EVENT && data[0] == HCI_EV_VENDOR)
		vendor_events++;
	if (type == HCI_EVENT)
		log_printf("bt: event %02x, %u bytes\n", data[0], len);
	else
		log_printf("bt: packet type %u, %u bytes\n", type, len);
}

static int fail(struct bt_info *info, const char *what, int status)
{
	uint32_t packets, hci_errors;
	struct uart_stats uart;
	uart_get_stats(BT_UART, &uart);
	hci_stats(&packets, &hci_errors);
	info->failed = what;
	info->status = status;
	char bad[32];
	hci_get_bad_bytes(bad, sizeof bad);
	log_printf("bt: %s failed: %d, cts %u, uart %lu/%lu/%lu, hci %lu/%lu%s%s\n", what, status,
		   uart_is_cts_active(BT_UART), uart.rx_bytes, uart.tx_bytes,
		   uart_sum_errors(&uart), packets, hci_errors, bad[0] ? ", stray" : "", bad);
	qca_stop();
	return status ? status : -EIO;
}

static int read_chip_version(uint8_t rsp[VERSION_LEN])
{
	const uint8_t request = PATCH_READ_VERSION;
	int ret = -EIO;
	for (unsigned attempt = 0; attempt < 3 && ret; attempt++) {
		unsigned len = VERSION_LEN;
		ret = hci_vendor_cmd(QCA_PATCH_COMMAND, &request, 1, rsp, &len, 500);
		if (!ret && (len < VERSION_LEN || rsp[0] || rsp[1] != REPLY_VERSION))
			ret = -EIO;
	}
	return ret;
}

/* The chip answers at the new rate, so it is held off until the UART has
 * that rate too. Not every chip answers: the caller has to check. */
static int set_fast_baud(void)
{
	static const uint8_t command[] = { (uint8_t)QCA_SET_BAUD, QCA_SET_BAUD >> 8, 1,
					   BAUD_FAST_CODE };
	uart_hold_rfr(BT_UART, true);
	int ret = hci_send(HCI_COMMAND, command, sizeof command);
	if (!ret)
		ret = uart_set_baud(BT_UART, BAUD_FAST);
	sleep_ms(10);
	hci_reset_parser();
	unsigned events_before = vendor_events;
	uart_hold_rfr(BT_UART, false);
	for (uint32_t start_t = time_ms();
	     !ret && vendor_events == events_before && time_ms() - start_t < 100;) {
		wdt_feed();
		hci_poll();
	}
	return ret;
}

enum segment_reply {
	SEGMENT_SILENT,
	SEGMENT_ANSWERED
};

static int send_segment(const uint8_t *data, unsigned len, enum segment_reply reply)
{
	uint8_t command[3 + 2 + SEGMENT_MAX] = { (uint8_t)QCA_PATCH_COMMAND, QCA_PATCH_COMMAND >> 8,
						 (uint8_t)(len + 2), PATCH_SEND_SEGMENT,
						 (uint8_t)len };
	memcpy(command + 5, data, len);
	wdt_feed();
	if (reply == SEGMENT_SILENT) {
		hci_poll();
		return hci_send(HCI_COMMAND, command, 5 + len);
	}
	uint8_t rsp[3];
	unsigned rsp_len = sizeof rsp;
	int ret = hci_vendor_cmd(QCA_PATCH_COMMAND, command + 3, (uint8_t)(len + 2), rsp, &rsp_len,
				 TIMEOUT_MS);
	if (ret)
		return ret;
	return rsp_len == sizeof rsp && !rsp[0] && rsp[1] == REPLY_SEGMENT && !rsp[2] ? 0 : -EIO;
}

/* The patch is read as it is sent, as it is too large to keep. Its last
 * segment is answered in every download mode. */
static int send_patch(const struct qca_patch *patch)
{
	for (uint32_t offset = 0; offset < patch->size;) {
		uint8_t segment[SEGMENT_MAX];
		uint32_t left = patch->size - offset;
		uint32_t len = left < SEGMENT_MAX ? left : SEGMENT_MAX;
		if (firmware_read_from(board->bt.fw_part, board->bt.patch, offset, segment, len) !=
		    (int)len)
			return -EIO;
		bool silent = patch->download_mode & DOWNLOAD_SKIP_EVENT && len < left;
		int ret = send_segment(segment, len, silent ? SEGMENT_SILENT : SEGMENT_ANSWERED);
		if (ret) {
			log_printf("bt: patch segment at %lu failed: %d\n", offset, ret);
			return ret;
		}
		offset += len;
	}
	return 0;
}

static int send_nvm(uint32_t size)
{
	for (uint32_t offset = 0; offset < size; offset += SEGMENT_MAX) {
		uint32_t left = size - offset;
		int ret = send_segment(nvm_file + offset, left < SEGMENT_MAX ? left : SEGMENT_MAX,
				       SEGMENT_ANSWERED);
		if (ret) {
			log_printf("bt: nvm segment at %lu failed: %d\n", offset, ret);
			return ret;
		}
	}
	return 0;
}

static int read_identity(struct bt_info *info)
{
	uint8_t rsp[249];
	unsigned len = 9;
	int ret = hci_cmd(HCI_READ_LOCAL_VERSION, NULL, 0, rsp, &len, 1000);
	if (ret || len < 9)
		return ret ? ret : -EIO;
	info->hci_version = rsp[1];
	info->hci_revision = le16(rsp + 2);
	info->lmp_version = rsp[4];
	info->manufacturer = le16(rsp + 5);
	info->lmp_subversion = le16(rsp + 7);
	len = 7;
	ret = hci_cmd(HCI_READ_BD_ADDR, NULL, 0, rsp, &len, 1000);
	if (ret || len < 7)
		return ret ? ret : -EIO;
	for (unsigned i = 0; i < 6; i++)
		info->bdaddr[i] = rsp[6 - i];
	len = sizeof rsp;
	if (!hci_cmd(HCI_READ_LOCAL_NAME, NULL, 0, rsp, &len, 1000) && len > 1) {
		unsigned name_len = len - 1 < sizeof info->name - 1 ? len - 1 :
								      sizeof info->name - 1;
		memcpy(info->name, rsp + 1, name_len);
		info->name[name_len] = 0;
	}
	return 0;
}

static int qca_start(const uint8_t *bdaddr, struct bt_info *info)
{
	memset(info, 0, sizeof *info);
	uint32_t start_t = time_ms();
	qca_stop();
	uint8_t header[QCA_PATCH_HEADER];
	struct qca_patch patch;
	int ret = firmware_read_from(board->bt.fw_part, board->bt.patch, 0, header, sizeof header);
	if (ret != (int)sizeof header)
		return fail(info, "patch file", ret < 0 ? ret : -EIO);
	if ((ret = qca_patch_parse(header, &patch)))
		return fail(info, "patch header", ret);
	int nvm_size =
		firmware_read_from(board->bt.fw_part, board->bt.nvm, 0, nvm_file, sizeof nvm_file);
	if (nvm_size < 0)
		return fail(info, "nvm file", nvm_size);
	if ((ret = qca_nvm_set_params(nvm_file, (uint32_t)nvm_size, bdaddr)))
		return fail(info, "nvm settings", ret);

	hci_reset_parser();
	hci_set_handler(log_packet);
	ibs_enabled = tx_awake = chip_awake = false;
	running = true;
	power_up();
	if (uart_init(BT_UART, board->bt.gpio, board->bt.func, BAUD_BOOT, true))
		return fail(info, "uart", -EIO);
	log_printf("bt: powered, cts %u\n", uart_is_cts_active(BT_UART));
	uint8_t version[VERSION_LEN];
	if ((ret = read_chip_version(version)))
		return fail(info, "chip version", ret);
	log_printf("bt: chip %08lx, product %lx, rom %04x, patch %04x\n", le32(version + 10),
		   le32(version + 2), le16(version + 8), le16(version + 6));
	if ((ret = set_fast_baud()) || (ret = read_chip_version(version)))
		return fail(info, "baud rate", ret);

	uint32_t patch_t = time_ms();
	log_printf("bt: patch %04x for rom %04x, product %x, %lu bytes, mode %u\n", patch.version,
		   patch.rom_build, patch.product, patch.size, patch.download_mode);
	if ((ret = send_patch(&patch)))
		return fail(info, "patch download", ret);
	sleep_ms(10);
	if ((ret = send_nvm((uint32_t)nvm_size)))
		return fail(info, "nvm download", ret);
	info->patch_ms = time_ms() - patch_t;
	if ((ret = hci_cmd(HCI_RESET, NULL, 0, NULL, NULL, TIMEOUT_MS)))
		return fail(info, "reset", ret);
	ibs_enabled = true;
	if ((ret = read_identity(info)))
		return fail(info, "read identity", ret);
	if (bdaddr && memcmp(info->bdaddr, bdaddr, sizeof info->bdaddr))
		log_printf("bt: the chip did not take the address\n");
	info->total_ms = time_ms() - start_t;
	log_printf("bt: up in %lu ms (patch %lu ms), lmp subversion %04x\n", info->total_ms,
		   info->patch_ms, info->lmp_subversion);
	/* A bit at the fast rate lasts a third of a microsecond, too short for
	 * a level. */
	wake_pin_falling(board->bt.mpm, true);
	return 0;
}

const struct bt_driver bt_qca = {
	.start = qca_start,
	.stop = qca_stop,
	.is_running = qca_is_running,
	.tx_activity = qca_tx_activity,
	.link_byte = qca_link_byte,
	.lpm_poll = qca_lpm_poll,
	.lpm_get_next_ms = qca_lpm_get_next_ms,
	.can_power_collapse = qca_can_power_collapse,
};
