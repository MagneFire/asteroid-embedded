/* Saves the previous boot's fault and last log lines to the store. */
#include <string.h>
#include "asteroid.h"
#include "lib/crc32.h"
#include "log.h"
#include "storage.h"

#define CRASH_KEEP  2u
#define CRASH_GAP_S 300u
#define CRASH_MAX   (KV_SLOT_SIZE / 16 < KV_VALUE_MAX ? KV_SLOT_SIZE / 16 : KV_VALUE_MAX)
#define HEAD_MAX    160u
#define RETRY_MS    5000u
#define TRIES       3u

_Static_assert(CRASH_MAX > HEAD_MAX + 128, "crash record room");

static char buf[CRASH_MAX + 1];
static bool done, tried;
static unsigned fails;
static uint32_t tried_t;

struct head {
	bool valid;
	uint32_t number, rtc, crc;
	unsigned rank;
};

static void key(char *k, unsigned i)
{
	snprintf(k, 12, "crash.%u", i);
}

static unsigned rank(const char *why)
{
	return !strncmp(why, "fault", 5) ? 2 : !strncmp(why, "stopped at ", 11) ? 1 : 0;
}

static struct head read_head(unsigned i)
{
	char k[12];
	key(k, i);
	struct head h = { 0 };
	int n = kv_get(k, buf, CRASH_MAX);
	if (n <= 0 || buf[0] != '#')
		return h;
	buf[n < (int)CRASH_MAX ? n : (int)CRASH_MAX] = 0;
	char *e, *nl = strchr(buf, '\n');
	if (nl)
		*nl = 0;
	h.number = strtoul(buf + 1, &e, 10);
	h.rtc = strtoul(e, &e, 10);
	h.valid = !strncmp(e, " crc ", 5);
	if (h.valid) {
		h.crc = strtoul(e + 5, &e, 16);
		h.rank = rank(e + (*e == ' '));
	}
	if (nl)
		*nl = '\n';
	return h;
}

static unsigned newest(struct head *h)
{
	unsigned at = 0;
	*h = (struct head){ 0 };
	for (unsigned i = 0; i < CRASH_KEEP; i++) {
		struct head x = read_head(i);
		if (x.valid && (!h->valid || (int32_t)(x.number - h->number) > 0)) {
			*h = x;
			at = i;
		}
	}
	return at;
}

static const char *why(char *s, size_t n)
{
	if (log_get_previous_record())
		return "fault";
	if (boot_get_previous_stage()) {
		snprintf(s, n, "stopped at %s", boot_get_previous_stage());
		return s;
	}
	return "reset while running";
}

static size_t tail(char *to, size_t room, uint32_t end)
{
	uint32_t pos = end > room ? end - room : 0;
	bool whole = !pos;
	size_t n = log_read(&pos, end, to, room), skip = 0;
	if (!whole || n != end) {
		while (skip < n && to[skip] != '\n')
			skip++;
		skip = skip < n ? skip + 1 : n;
	}
	memmove(to, to + skip, n - skip);
	return n - skip;
}

static size_t head(char *to, uint32_t n, uint32_t rtc, uint32_t crc)
{
	char w[24];
	int hl = snprintf(to, HEAD_MAX, "#%lu %lu crc %08lx %s, %s, %s\n", n, rtc, crc,
			  why(w, sizeof w), boot_get_reason(), build_id);
	if (hl < 0)
		return 0;
	if (hl > (int)HEAD_MAX - 1) {
		hl = (int)HEAD_MAX - 1;
		to[hl - 1] = '\n';
	}
	return (size_t)hl;
}

/* *crc skips the first line, which has the time saved. */
static size_t build(uint32_t n, uint32_t *crc)
{
	char h[HEAD_MAX];
	const char *rec = log_get_previous_record();
	uint32_t end = log_get_previous_end(), rtc = rtc_is_valid() ? rtc_read() : 0;
	size_t hl = head(h, n, rtc, 0), at = hl;
	if (rec) {
		size_t room = CRASH_MAX - hl - 4, rl = strlen(rec), cap = end ? room / 2 : room;
		rl = rl < cap ? rl : cap;
		memcpy(buf + at, rec, rl);
		at += rl;
		if (rl && buf[at - 1] != '\n')
			buf[at++] = '\n';
	}
	memcpy(buf + at, "--\n", 3);
	at += 3;
	if (end)
		at += tail(buf + at, CRASH_MAX - at, end);
	*crc = crc32(0, buf + hl, at - hl);
	head(h, n, rtc, *crc);
	memcpy(buf, h, hl);
	return at;
}

/* 1 when there is nothing to write, 0 once written, < 0 to try again. */
static int save(void)
{
	bool ring = log_get_previous_end() != 0;
	if (!log_get_previous_record() &&
	    !(ring && (boot_get_previous_stage() || boot_has_previous_run())))
		return 1;
	if (kv_get("crash.0", buf, 0) == -EIO)
		return -EIO;
	struct head last;
	unsigned at = newest(&last);
	uint32_t crc, n = last.valid ? last.number + 1 : 1;
	size_t len = build(n, &crc);
	if (last.valid && last.crc == crc) {
		log_printf("crash: #%lu already saved\n", last.number);
		return 1;
	}
	char k[12], w[24];
	uint32_t now = rtc_is_valid() ? rtc_read() : 0;
	bool near = last.valid &&
		    (now && last.rtc ? now >= last.rtc && now - last.rtc < CRASH_GAP_S :
				       !now && !last.rtc);
	if (near && rank(why(w, sizeof w)) <= last.rank) {
		log_printf("crash: not saved, #%lu was %lu s ago\n", last.number, now - last.rtc);
		return 1;
	}
	key(k, !last.valid ? 0 : near ? at : (at + 1) % CRASH_KEEP);
	int ret = kv_set(k, buf, (unsigned)len);
	if (ret)
		return ret < 0 ? ret : -EIO;
	log_printf("crash: #%lu saved in %s, %u bytes\n", n, k, (unsigned)len);
	return 0;
}

void crashlog_poll(uint32_t now)
{
	if (done || (tried && now - tried_t < RETRY_MS))
		return;
	tried = true;
	tried_t = now;
	int ret = save();
	done = ret >= 0 || ++fails >= TRIES;
	if (ret < 0 && done)
		log_printf("crash: not saved: %d\n", ret);
}

void crashlog_command(const char *args, void (*say)(const char *fmt, ...))
{
	char k[12];
	if (!strcmp(args, "clear")) {
		for (unsigned i = 0; i < CRASH_KEEP; i++) {
			key(k, i);
			kv_del(k);
		}
		return;
	}
	if (*args) {
		say("usage: crash [clear]\n");
		return;
	}
	struct head last;
	unsigned at = newest(&last), shown = 0;
	for (unsigned j = 1; last.valid && j <= CRASH_KEEP; j++) {
		key(k, (at + j) % CRASH_KEEP);
		int n = kv_get(k, buf, CRASH_MAX);
		if (n <= 0)
			continue;
		buf[n < (int)CRASH_MAX ? n : (int)CRASH_MAX] = 0;
		say("%s:\n", k);
		for (const char *s = buf; *s;) {
			const char *nl = strchr(s, '\n');
			int len = nl ? (int)(nl - s) : (int)strlen(s);
			say("%.*s\n", len, s);
			s += len + (nl != NULL);
		}
		shown++;
	}
	if (!shown)
		say("no crashes saved\n");
}
