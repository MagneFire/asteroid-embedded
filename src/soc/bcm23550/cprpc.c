/* What the CP asks of the AP over CAPI2, and what it logs.
 *
 * An RPC message is XDR, big-endian words: the message type, the
 * sender's client index, the transaction ID, the client ID, the message
 * ID, a pointer flag, the payload, and last the sender's XDR client. A
 * request is acked with that index, ID and XDR client before it is
 * answered; responses and acks are not acked. The SIM requests are only
 * acked, as stock does: an answer has the CP poll for a SIM.
 *
 * The CP's log endpoint carries records behind a 0xa5c3 magic, text or
 * binary; text records are logged as lines. */
#include "asteroid.h"

#define RPC_REQUEST  0u
#define RPC_RESPONSE 1u
#define RPC_ACK      2u
#define RPC_CHANNEL0 0xcdu

#define MSG_ACK            0x3ffeu
#define MSG_SIM_READY_REQ  0x4b06u
#define MSG_SIM_ACTIVE_REQ 0x4b08u
#define MSG_NORF_REQ       0x4012u
#define MSG_NORF_RSP       0x4013u
/* What capi2test sends, with the client ID the vendor's run got. */
#define CAPI2_CLIENT 66u
#define CAPI2_TABLE  1u
#define CAPI2_DIALOG 0x80000000u

#define SEEN_MAX 32u

#define LOG_MAGIC0   0xa5u
#define LOG_MAGIC1   0xc3u
#define LOG_HEADER   13u
#define LOG_TEXT     2u
#define LOG_LINE_MAX 120u
#define LOG_BURST    50u
#define LOG_PER_S    10u

static uint32_t sim_ready, sim_active, send_fails, norf_sent, norf_answers;
static uint32_t seen[SEEN_MAX];
static uint32_t seen_count, unknown;
static bool cplog;
static uint32_t log_tokens = LOG_BURST, log_refill, log_lines, log_dropped, log_dropped_told;

static uint32_t be32(const volatile uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool send(uint8_t channel, uint8_t context, uint32_t msg, const uint32_t *w, unsigned n)
{
	uint8_t data[16 * 4];
	const uint8_t header[4] = { channel ? channel : RPC_CHANNEL0, context, msg & 0xff,
				    msg >> 8 & 0xff };
	for (unsigned i = 0; i < n; i++) {
		data[4 * i] = (uint8_t)(w[i] >> 24);
		data[4 * i + 1] = (uint8_t)(w[i] >> 16);
		data[4 * i + 2] = (uint8_t)(w[i] >> 8);
		data[4 * i + 3] = (uint8_t)w[i];
	}
	if (ipc_send(header, data, 4 * n))
		return true;
	send_fails++;
	return false;
}

static void ack(uint32_t index, uint32_t tid, uint32_t client, uint32_t xdr)
{
	const uint32_t w[] = { RPC_ACK, index, tid, client, MSG_ACK, 1, 0, 0, xdr };
	send(client, xdr, MSG_ACK, w, ARRAY_SIZE(w));
}

/* MSG_SYS_POWERUP_NORF_REQ for one SIM: the RPC request, then the CAPI2
 * request with its ClientInfo, then the XDR client. */
static bool send_norf(uint32_t sim)
{
	static uint32_t ref;
	ref++;
	const uint32_t w[] = {
		RPC_REQUEST,
		CAPI2_TABLE,
		0,
		CAPI2_CLIENT,
		MSG_NORF_REQ,
		1,
		CAPI2_CLIENT,
		MSG_NORF_REQ,
		MSG_NORF_RSP,
		0,
		CAPI2_CLIENT,
		ref,
		CAPI2_DIALOG | ref,
		sim,
		0,
		CAPI2_CLIENT,
	};
	return send(CAPI2_CLIENT, CAPI2_CLIENT, MSG_NORF_REQ, w, ARRAY_SIZE(w));
}

bool cprpc_send_norf(void)
{
	bool ok = send_norf(1) && send_norf(2);
	norf_sent += ok;
	return ok;
}

static bool first_time(uint32_t type, uint32_t msg)
{
	uint32_t key = type << 16 | (msg & 0xffff);
	for (uint32_t i = 0; i < seen_count; i++)
		if (seen[i] == key)
			return false;
	if (seen_count < SEEN_MAX)
		seen[seen_count++] = key;
	return true;
}

void cprpc_rx(const volatile uint8_t *d, uint32_t len)
{
	if (len < 28 || len % 4)
		return;
	uint32_t type = be32(d), index = be32(d + 4), tid = be32(d + 8), client = be32(d + 12);
	uint32_t msg = be32(d + 16), xdr = be32(d + len - 4);
	if (type == RPC_RESPONSE && msg == MSG_NORF_RSP) {
		norf_answers++;
		log_printf("modem: no-RF answered, %lu bytes\n", len);
		return;
	}
	if (type == RPC_ACK)
		return;
	if (type == RPC_REQUEST && client < 256 && xdr < 256) {
		if (msg == MSG_SIM_READY_REQ && len >= 40) {
			if (!sim_ready++)
				log_printf("modem: CP asks if SIM LDO %lu is ready\n",
					   be32(d + 32));
			ack(index, tid, client, xdr);
			return;
		}
		if (msg == MSG_SIM_ACTIVE_REQ && len >= 44) {
			if (!sim_active++)
				log_printf("modem: CP asks for SIM LDO %lu at volt %lu\n",
					   be32(d + 32), be32(d + 36));
			ack(index, tid, client, xdr);
			return;
		}
	}
	if (type == RPC_REQUEST)
		unknown++;
	if (first_time(type, msg))
		log_printf("modem: CP %s %04lx, table %lu tid %lu client %lu xdr %lu, %lu bytes\n",
			   type == RPC_REQUEST ? "request, not answered," : "message", msg, index,
			   tid, client, xdr, len);
}

static bool log_budget(void)
{
	uint32_t now = time_ms(), add = (now - log_refill) * LOG_PER_S / 1000;
	if (add) {
		log_tokens = log_tokens + add > LOG_BURST ? LOG_BURST : log_tokens + add;
		log_refill = now;
	}
	if (!log_tokens) {
		log_dropped++;
		return false;
	}
	log_tokens--;
	return true;
}

static void cplog_line(uint32_t stamp, const volatile uint8_t *t, uint32_t n)
{
	char line[LOG_LINE_MAX + 1];
	uint32_t o = 0;
	for (uint32_t i = 0; i < n && o < LOG_LINE_MAX; i++) {
		uint8_t c = t[i];
		if (c == '\r' || c == '\n' || (!c && i + 1 == n))
			continue;
		line[o++] = c >= ' ' && c < 0x7f ? (char)c : '.';
	}
	line[o] = 0;
	if (!o || !log_budget())
		return;
	if (log_dropped != log_dropped_told) {
		log_printf("modem: cp log, %lu lines dropped\n", log_dropped - log_dropped_told);
		log_dropped_told = log_dropped;
	}
	log_lines++;
	log_printf("cp %lu: %s\n", stamp, line);
}

void cplog_rx(const volatile uint8_t *d, uint32_t len)
{
	if (!cplog)
		return;
	uint32_t i = 0;
	while (i + LOG_HEADER <= len) {
		if (d[i] != LOG_MAGIC0 || d[i + 1] != LOG_MAGIC1) {
			i++;
			continue;
		}
		uint32_t n = (uint32_t)d[i + 10] << 8 | d[i + 11];
		if (n > len - i - LOG_HEADER)
			return;
		if (d[i + 9] == LOG_TEXT)
			cplog_line(be32(d + i + 4), d + i + LOG_HEADER, n);
		i += LOG_HEADER + n;
	}
}

void cplog_set_enabled(bool enabled)
{
	cplog = enabled;
}

void cprpc_status(say_fn say)
{
	say("no-RF sent %lu, answered %lu, cp asked sim ready %lu, sim activate %lu, unanswered "
	    "%lu, send fails %lu\ncp log %s, %lu lines, %lu dropped\n",
	    norf_sent, norf_answers, sim_ready, sim_active, unknown, send_fails,
	    cplog ? "on" : "off", log_lines, log_dropped);
}
