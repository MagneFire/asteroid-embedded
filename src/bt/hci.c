/* HCI over the H4 UART transport: a packet type byte, then the packet
 * (event: code, length; ACL: handle, 16-bit length; SCO: handle, length).
 * The receive side is a byte parser over the UART ring, run from the
 * main loop; command complete and command status events for the command
 * being waited on end hci_cmd, everything else goes to the handler.
 * A link that carries whole packets, such as the WCNSS's SMD channels,
 * can take the UART's place. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "bt.h"

#define MAX_PACKET (4 + 1024)

static uint8_t pkt[MAX_PACKET], txbuf[1 + MAX_PACKET];
static uint8_t type;
static unsigned have, need;
static bool payload;
static hci_packet_fn handler;
static uint32_t packets, errors;
static const struct hci_link *link;

static struct {
	uint16_t opcode;
	volatile bool done;
	uint8_t *rsp;
	unsigned max, len;
	int status;
	bool for_vendor_event;
} waiting;

static unsigned header_len(uint8_t t)
{
	return t == HCI_EVENT ? 2 : t == HCI_ACL ? 4 : t == HCI_SCO ? 3 : 0;
}

static unsigned payload_len(void)
{
	return type == HCI_EVENT ? pkt[1] :
	       type == HCI_ACL   ? (unsigned)(pkt[2] | pkt[3] << 8) :
				   pkt[2];
}

static void finish_wait(int status, const uint8_t *data, unsigned len)
{
	waiting.status = status;
	waiting.len = len < waiting.max ? len : waiting.max;
	if (waiting.rsp && waiting.len)
		memcpy(waiting.rsp, data, waiting.len);
	waiting.done = true;
}

static void deliver(void)
{
	packets++;
	if (type == HCI_EVENT && waiting.opcode && !waiting.done) {
		if (waiting.for_vendor_event && pkt[0] == HCI_EV_VENDOR) {
			finish_wait(0, pkt + 2, pkt[1]);
			return;
		}
		if (pkt[0] == HCI_EV_COMMAND_COMPLETE && pkt[1] >= 3 &&
		    (pkt[3] | pkt[4] << 8) == waiting.opcode) {
			int status = pkt[1] > 3 ? pkt[5] : 0;
			if (status || !waiting.for_vendor_event)
				finish_wait(status, pkt + 5, pkt[1] - 3u);
			return;
		}
		if (pkt[0] == HCI_EV_COMMAND_STATUS && pkt[1] >= 4 &&
		    (pkt[4] | pkt[5] << 8) == waiting.opcode) {
			if (pkt[2] || !waiting.for_vendor_event)
				finish_wait(pkt[2], NULL, 0);
			return;
		}
	}
	if (handler)
		handler(type, pkt, have);
}

/* The last bytes that started no packet, for the log of a controller
 * that answers at another rate or not at all. */
static uint8_t bad[8];
static unsigned bad_n;

static void feed(uint8_t c)
{
	if (!type) {
		if (bt_link_byte(c))
			return;
		need = header_len(c);
		if (!need) {
			bad[bad_n++ % sizeof bad] = c;
			errors++;
			return;
		}
		type = c;
		have = 0;
		payload = false;
		return;
	}
	pkt[have++] = c;
	if (have < need)
		return;
	if (!payload) {
		payload = true;
		need += payload_len();
		if (need > sizeof pkt) {
			errors++;
			type = 0;
			return;
		}
		if (have < need)
			return;
	}
	deliver();
	type = 0;
}

/* A byte the controller's driver took off the UART itself. */
void hci_rx_byte(uint8_t c)
{
	feed(c);
}

void hci_reset_parser(void)
{
	type = 0;
	have = need = 0;
	waiting.opcode = 0;
}

void hci_set_handler(hci_packet_fn fn)
{
	handler = fn;
}

void hci_set_link(const struct hci_link *l)
{
	link = l;
	hci_reset_parser();
}

bool hci_link_is_attached(void)
{
	return link != NULL;
}

bool hci_link_is_idle(void)
{
	return link && link->idle && link->idle();
}

void hci_link_wakes(uint32_t *irqs, uint32_t *empty)
{
	*irqs = *empty = 0;
	if (link && link->wakes)
		link->wakes(irqs, empty);
}

void hci_rx_packet(uint8_t t, const uint8_t *p, unsigned n)
{
	if (n < header_len(t) || n > sizeof pkt) {
		errors++;
		return;
	}
	memcpy(pkt, p, n);
	type = t;
	have = n;
	if (header_len(t) + payload_len() == n)
		deliver();
	else
		errors++;
	type = 0;
}

/* Stops at the end of a packet, the rest stays in the UART's ring. */
bool hci_poll_batch(unsigned max_packets)
{
	uint8_t buf[64];
	uint32_t first = packets;
	if (link) {
		link->poll();
		return false;
	}
	while (packets - first < max_packets) {
		unsigned want = type ? need - have : 1;
		unsigned len = uart_read(BT_UART, buf, want < sizeof buf ? want : sizeof buf);
		if (!len)
			return false;
		for (unsigned i = 0; i < len; i++)
			feed(buf[i]);
	}
	return true;
}

void hci_poll(void)
{
	hci_poll_batch(UINT32_MAX);
}

int hci_send(uint8_t t, const uint8_t *p, unsigned n)
{
	if (n > MAX_PACKET)
		return -EINVAL;
	if (link)
		return link->send(t, p, n);
	bt_tx_activity();
	txbuf[0] = t;
	memcpy(txbuf + 1, p, n);
	return uart_write(BT_UART, txbuf, n + 1);
}

static int run_command(uint16_t opcode, const void *param, uint8_t plen, uint8_t *rsp,
		       unsigned *rsp_len, uint32_t timeout_ms)
{
	uint8_t c[3 + 255];
	c[0] = (uint8_t)opcode;
	c[1] = (uint8_t)(opcode >> 8);
	c[2] = plen;
	if (plen)
		memcpy(c + 3, param, plen);
	waiting.opcode = opcode;
	waiting.done = false;
	waiting.rsp = rsp;
	waiting.max = rsp_len ? *rsp_len : 0;
	waiting.len = 0;
	waiting.status = 0;
	if (hci_send(HCI_COMMAND, c, 3u + plen)) {
		waiting.opcode = 0;
		return -EIO;
	}
	uint32_t t0 = time_ms();
	while (!waiting.done) {
		hci_poll();
		wdt_feed();
		if (!waiting.done && time_ms() - t0 > timeout_ms) {
			waiting.opcode = 0;
			return -ETIMEDOUT;
		}
	}
	waiting.opcode = 0;
	if (rsp_len)
		*rsp_len = waiting.len;
	return waiting.status;
}

int hci_cmd(uint16_t opcode, const void *param, uint8_t plen, uint8_t *rsp, unsigned *rsp_len,
	    uint32_t timeout_ms)
{
	waiting.for_vendor_event = false;
	return run_command(opcode, param, plen, rsp, rsp_len, timeout_ms);
}

int hci_vendor_cmd(uint16_t opcode, const void *param, uint8_t plen, uint8_t *rsp,
		   unsigned *rsp_len, uint32_t timeout_ms)
{
	waiting.for_vendor_event = true;
	return run_command(opcode, param, plen, rsp, rsp_len, timeout_ms);
}

void hci_stats(uint32_t *p, uint32_t *e)
{
	*p = packets;
	*e = errors;
}

unsigned hci_get_bad_bytes(char *out, unsigned size)
{
	unsigned n = bad_n < sizeof bad ? bad_n : sizeof bad, len = 0;
	out[0] = 0;
	for (unsigned i = 0; i < n && len + 3 < size; i++)
		len += (unsigned)snprintf(out + len, size - len, " %02x",
					  bad[(bad_n - n + i) % sizeof bad]);
	return n;
}
