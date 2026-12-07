/* The CP request acks, the no-RF request and CP log decoding against
 * messages taken from a run on the watch. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "cprpc.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static uint32_t now;
static char logged[16][160];
static unsigned n_logged;
static uint8_t sent[8][4 + 64];
static uint32_t sent_len[8];
static unsigned n_sent;
static bool send_full;

uint32_t time_ms(void)
{
	return now;
}

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (n_logged < 16)
		vsnprintf(logged[n_logged++], sizeof logged[0], fmt, ap);
	va_end(ap);
}

bool ipc_send(const uint8_t header[4], const void *data, uint32_t len)
{
	if (send_full || n_sent == 8 || len > 64)
		return false;
	memcpy(sent[n_sent], header, 4);
	memcpy(sent[n_sent] + 4, data, len);
	sent_len[n_sent++] = len;
	return true;
}

static void words(uint8_t *out, const uint32_t *w, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		out[4 * i] = (uint8_t)(w[i] >> 24);
		out[4 * i + 1] = (uint8_t)(w[i] >> 16);
		out[4 * i + 2] = (uint8_t)(w[i] >> 8);
		out[4 * i + 3] = (uint8_t)w[i];
	}
}

static bool sent_is(unsigned i, const uint8_t hdr[4], const uint32_t *w, unsigned n)
{
	uint8_t want[64];
	words(want, w, n);
	return i < n_sent && sent_len[i] == 4 * n && !memcmp(sent[i], hdr, 4) &&
	       !memcmp(sent[i] + 4, want, 4 * n);
}

static void reset(void)
{
	n_logged = n_sent = 0;
}

static void sim_requests(void)
{
	static const uint32_t ready[] = { 0, 7, 3, 0, 0x4b06, 1, 0x4b07, 0, 1, 0x79 };
	static const uint32_t active[] = { 0, 7, 5, 0, 0x4b08, 1, 0x4b09, 0, 1, 2, 0x79 };
	uint8_t d[44];

	reset();
	words(d, ready, ARRAY_SIZE(ready));
	cprpc_rx(d, sizeof ready);
	const uint8_t ack_hdr[4] = { 0xcd, 0x79, 0xfe, 0x3f };
	const uint32_t ack3[] = { 2, 7, 3, 0, 0x3ffe, 1, 0, 0, 0x79 };
	CHECK(n_sent == 1 && sent_is(0, ack_hdr, ack3, ARRAY_SIZE(ack3)));
	CHECK(n_logged == 1 && strstr(logged[0], "LDO 1 is ready"));

	reset();
	cprpc_rx(d, sizeof ready);
	CHECK(n_sent == 1 && n_logged == 0);

	reset();
	words(d, active, ARRAY_SIZE(active));
	cprpc_rx(d, sizeof active);
	const uint32_t ack5[] = { 2, 7, 5, 0, 0x3ffe, 1, 0, 0, 0x79 };
	CHECK(n_sent == 1 && sent_is(0, ack_hdr, ack5, ARRAY_SIZE(ack5)));
	CHECK(n_logged == 1 && strstr(logged[0], "volt 2"));

	reset();
	send_full = true;
	cprpc_rx(d, sizeof active);
	send_full = false;
	CHECK(send_fails == 1);
}

static void norf_request(void)
{
	const uint8_t hdr[4] = { 0x42, 0x42, 0x12, 0x40 };
	const uint32_t sim1[] = { 0,      1, 0,    0x42, 0x4012,     1, 0x42, 0x4012,
				  0x4013, 0, 0x42, 1,    0x80000001, 1, 0,    0x42 };

	reset();
	CHECK(cprpc_norf() && n_sent == 2 && norf_sent == 1);
	CHECK(sent_is(0, hdr, sim1, ARRAY_SIZE(sim1)));
	CHECK(sent_len[1] == sizeof sim1 && sent[1][4 + 13 * 4 + 3] == 2);
}

static void other_messages(void)
{
	static const uint32_t cpps[] = { 0, 9, 1, 0, 0x0122, 1, 0x0123, 0, 4, 0x7b };
	static const uint32_t ack[] = { 2, 1, 0, 0x42, 0x3ffe, 1, 0, 0, 0 };
	static const uint32_t norf[] = { 1, 0, 0, 0x42, 0x4013, 1, 0x42, 0x4013, 0 };
	static const uint32_t note[] = { 1, 0, 0, 0, 0x0c91, 1, 0, 0x0c91, 0 };
	uint8_t d[40];

	reset();
	words(d, cpps, ARRAY_SIZE(cpps));
	cprpc_rx(d, sizeof cpps);
	cprpc_rx(d, sizeof cpps);
	CHECK(n_sent == 0 && unknown == 2);
	CHECK(n_logged == 1 && strstr(logged[0], "request, not answered, 0122, table 9") &&
	      strstr(logged[0], "xdr 123"));

	reset();
	words(d, ack, ARRAY_SIZE(ack));
	cprpc_rx(d, sizeof ack);
	CHECK(n_logged == 0 && n_sent == 0);
	words(d, norf, ARRAY_SIZE(norf));
	cprpc_rx(d, sizeof norf);
	CHECK(n_logged == 1 && strstr(logged[0], "no-RF answered") && n_sent == 0 &&
	      norf_answers == 1);
	n_logged = 0;
	words(d, note, ARRAY_SIZE(note));
	cprpc_rx(d, sizeof note);
	cprpc_rx(d, sizeof note);
	CHECK(n_logged == 1 && strstr(logged[0], "message 0c91"));
}

static void cp_log(void)
{
	/* rx 3 of the run: one whole text record, then a cut-off one. */
	static const uint8_t rec[] = { 0xa5, 0xc3, 0x13, 0x01, 0x00, 0x00, 0x02, 0x5e, 0x00, 0x02,
				       0x00, 0x0b, 0xe9, '(',  'I',  'n',  'i',  't',  ' ',  'G',
				       'M',  'C',  'R',  ')',  0x03, 0x2e, 0xa5, 0xc3, 0x14, 0x01,
				       0x00, 0x00, 0x02, 0x60, 0x00, 0x02, 0x00, 0x40, 0x11, '(' };
	static const uint8_t bin[] = { 0xa5, 0xc3, 0xa6, 0x01, 0,    0,    0x39, 0x6f,
				       0x20, 0x01, 0x00, 0x03, 0x0f, 0x00, 0x42, 0x01 };

	reset();
	cplog_rx(rec, sizeof rec);
	CHECK(n_logged == 0);
	cplog_set(true);
	cplog_rx(rec, sizeof rec);
	CHECK(n_logged == 1 && !strcmp(logged[0], "cp 606: (Init GMCR)\n"));

	reset();
	cplog_rx(bin, sizeof bin);
	CHECK(n_logged == 0);

	reset();
	cplog_set(false);
	cplog_rx(rec, sizeof rec);
	CHECK(n_logged == 0);
	cplog_set(true);

	/* The burst runs out, then one line a tenth of a second comes back. */
	reset();
	for (unsigned i = 0; i < LOG_BURST + 5; i++)
		cplog_rx(rec, sizeof rec);
	CHECK(log_dropped == 6);
	now += 100;
	n_logged = 0;
	cplog_rx(rec, sizeof rec);
	CHECK(n_logged == 2 && strstr(logged[0], "6 lines dropped"));
}

int main(void)
{
	sim_requests();
	norf_request();
	other_messages();
	cp_log();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
