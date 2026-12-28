/* Phone notifications as the AsteroidOS notification service receives
 * them: XML-like <insert> and <removed> messages, split over as many
 * characteristic writes as the MTU needs, so writes are collected until a
 * message ends; one too long to keep has its longest field cut. An insert
 * with a known id replaces that notification. A snoozed notification is put
 * aside until its time (RTC seconds) and then comes back as new, unless the
 * phone removed or replaced it meanwhile. */
#include <string.h>
#include "asteroid.h"
#include "lib/utf8.h"
#include "notify.h"

static char msg[2048];
static unsigned msg_len;
static struct notification list[NOTIFY_MAX], aside[SNOOZE_MAX];
static uint32_t aside_until[SNOOZE_MAX];
static unsigned count, asides;
static uint32_t serial;

static const char *find_tag(const char *s, const char *end, const char *tag, const char **body_end)
{
	char open[16], close[16];
	size_t tl = strlen(tag);
	if (tl + 3 > sizeof open)
		return NULL;
	open[0] = '<';
	memcpy(open + 1, tag, tl);
	open[tl + 1] = '>';
	open[tl + 2] = 0;
	close[0] = '<';
	close[1] = '/';
	memcpy(close + 2, tag, tl);
	close[tl + 2] = '>';
	close[tl + 3] = 0;
	size_t ol = tl + 2, cl = tl + 3;
	for (const char *p = s; p + ol <= end; p++) {
		if (memcmp(p, open, ol))
			continue;
		const char *b = p + ol;
		for (const char *q = b; q + cl <= end; q++)
			if (!memcmp(q, close, cl)) {
				*body_end = q;
				return b;
			}
		return NULL;
	}
	return NULL;
}

/* A numeric character reference, &#dec; or &#xhex;, at b before e: its
 * length with the code point in *cp, or 0. */
static unsigned char_ref(const char *b, const char *e, uint32_t *cp)
{
	if (e - b < 4 || b[1] != '#')
		return 0;
	const char *p = b + 2;
	unsigned base = 10;
	if (*p == 'x' || *p == 'X') {
		base = 16;
		p++;
	}
	const char *digits = p;
	uint32_t v = 0;
	for (; p < e && *p != ';'; p++) {
		unsigned d, lc = (unsigned)*p | 0x20;
		if (*p >= '0' && *p <= '9')
			d = (unsigned)(*p - '0');
		else if (base == 16 && lc >= 'a' && lc <= 'f')
			d = lc - 'a' + 10;
		else
			return 0;
		v = v * base + d;
		if (v > 0x10ffff)
			return 0;
	}
	if (p == digits || p == e || !v || (v >= 0xd800 && v <= 0xdfff))
		return 0;
	*cp = v;
	return (unsigned)(p + 1 - b);
}

static void field(const char *s, const char *end, const char *tag, char *out, unsigned size)
{
	static const struct {
		const char *name;
		char ascii;
	} entities[] = { { "&amp;", '&' },
			 { "&lt;", '<' },
			 { "&gt;", '>' },
			 { "&quot;", '"' },
			 { "&apos;", '\'' } };

	const char *e, *b = find_tag(s, end, tag, &e);
	unsigned n = 0;
	for (; b && b < e && n < size - 1; b++) {
		char c = *b, u[4];
		uint32_t cp;
		unsigned ref = c == '&' ? char_ref(b, e, &cp) : 0;
		if (ref) {
			unsigned k = utf8_put(u, cp);
			if (n + k > size - 1)
				break;
			memcpy(out + n, u, k);
			n += k;
			b += ref - 1;
			continue;
		}
		if (c == '&')
			for (unsigned i = 0; i < ARRAY_SIZE(entities); i++) {
				size_t l = strlen(entities[i].name);
				if ((size_t)(e - b) >= l && !memcmp(b, entities[i].name, l)) {
					c = entities[i].ascii;
					b += l - 1;
					break;
				}
			}
		out[n++] = c;
	}
	if (b && b < e)
		n = utf8_cut(out, n);
	out[n] = 0;
}

static int find_id(int32_t id)
{
	for (unsigned i = 0; i < count; i++)
		if (list[i].id == id)
			return (int)i;
	return -1;
}

static void remove_at(unsigned i)
{
	memmove(&list[i], &list[i + 1], (count - i - 1) * sizeof list[0]);
	count--;
	serial++;
}

static void unsnooze_at(unsigned i)
{
	memmove(&aside[i], &aside[i + 1], (asides - i - 1) * sizeof aside[0]);
	memmove(&aside_until[i], &aside_until[i + 1], (asides - i - 1) * sizeof aside_until[0]);
	asides--;
}

static void drop_snoozed(int32_t id)
{
	for (unsigned i = asides; i--;)
		if (aside[i].id == id)
			unsnooze_at(i);
}

static struct notification *add(void)
{
	if (count == NOTIFY_MAX)
		remove_at(0);
	return &list[count++];
}

static void handle(const char *s, const char *end)
{
	char id_text[16];
	field(s, end, "id", id_text, sizeof id_text);
	int32_t id = id_text[0] == '-' ? -(int32_t)strtoul(id_text + 1, NULL, 10) :
					 (int32_t)strtoul(id_text, NULL, 10);
	const char *e;
	if (find_tag(s, end, "insert", &e)) {
		char app[sizeof list[0].app], summary[sizeof list[0].summary],
			body[sizeof list[0].body];
		field(s, end, "an", app, sizeof app);
		field(s, end, "su", summary, sizeof summary);
		field(s, end, "bo", body, sizeof body);
		if (!app[0] && !summary[0] && !body[0]) {
			log_printf("notify: nothing to show in %.*s\n",
				   (int)(end - s < 120 ? end - s : 120), s);
			return;
		}
		int i = find_id(id);
		if (i >= 0)
			remove_at((unsigned)i);
		drop_snoozed(id);
		struct notification *n = add();
		memset(n, 0, sizeof *n);
		n->id = id;
		field(s, end, "pn", n->package, sizeof n->package);
		memcpy(n->app, app, sizeof app);
		field(s, end, "ai", n->icon, sizeof n->icon);
		memcpy(n->summary, summary, sizeof summary);
		memcpy(n->body, body, sizeof body);
		field(s, end, "vb", n->vibrate, sizeof n->vibrate);
		n->time = rtc_read();
		n->seq = ++serial;
		log_printf("notify: %ld from %s: %s\n", (long)id, n->app, n->summary);
	} else if (find_tag(s, end, "removed", &e)) {
		int i = find_id(id);
		if (i >= 0)
			remove_at((unsigned)i);
		drop_snoozed(id);
		log_printf("notify: %ld removed%s\n", (long)id, i < 0 ? " (unknown)" : "");
	}
}

#define ROOM 160u

static bool skipping;

/* Makes room by shortening the longest field text, not splitting an entity
 * or a character. If that is the field still arriving, the rest of its text
 * is skipped. */
static void make_room(void)
{
	unsigned best = 0, best_len = 0, start = 0;
	bool text = false;
	for (unsigned i = 0; i <= msg_len; i++) {
		if (i == msg_len || msg[i] == '<') {
			if (text && i - start > best_len) {
				best = start;
				best_len = i - start;
			}
			text = false;
		} else if (msg[i] == '>') {
			text = true;
			start = i + 1;
		}
	}
	if (best_len <= ROOM) {
		log_printf("notify: message over %u bytes dropped\n", (unsigned)sizeof msg);
		msg_len = 0;
		return;
	}
	unsigned end = best + best_len, n = end - ROOM;
	for (unsigned i = n; i-- > best && i + 12 > n && msg[i] != ';';)
		if (msg[i] == '&') {
			n = i;
			break;
		}
	n = utf8_cut(msg, n);
	if (n < best)
		n = best;
	skipping = end == msg_len;
	memmove(msg + n, msg + end, msg_len - end);
	msg_len -= end - n;
	log_printf("notify: message over %u bytes cut\n", (unsigned)sizeof msg);
}

static bool ended(void)
{
	static const char *const ends[] = { "</insert>", "</removed>" };
	for (unsigned i = 0; i < ARRAY_SIZE(ends); i++) {
		size_t l = strlen(ends[i]);
		if (msg_len >= l && !memcmp(msg + msg_len - l, ends[i], l))
			return true;
	}
	return false;
}

void notify_feed(const uint8_t *p, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		char c = (char)p[i];
		if (msg_len == sizeof msg)
			make_room();
		/* Text never holds a raw '<', so the next one closes the cut field. */
		if (skipping && c != '<')
			continue;
		skipping = false;
		msg[msg_len++] = c;
		if (c == '>' && ended()) {
			handle(msg, msg + msg_len);
			msg_len = 0;
		}
	}
}

unsigned notify_get_count(void)
{
	return count;
}

const struct notification *notify_get(unsigned i)
{
	return i < count ? &list[i] : NULL;
}

void notify_dismiss(int32_t id)
{
	int i = find_id(id);
	if (i >= 0)
		remove_at((unsigned)i);
}

void notify_dismiss_all(void)
{
	if (count) {
		count = 0;
		serial++;
	}
}

static void bring_back(unsigned i, uint32_t now)
{
	struct notification *n = add();
	*n = aside[i];
	n->time = now;
	n->seq = ++serial;
	log_printf("notify: %ld back from snooze\n", (long)n->id);
	unsnooze_at(i);
}

void notify_snooze(int32_t id, uint32_t until)
{
	int i = find_id(id);
	if (i < 0)
		return;
	struct notification n = list[i];
	remove_at((unsigned)i);
	if (asides == SNOOZE_MAX)
		bring_back(0, rtc_read());
	aside[asides] = n;
	aside_until[asides++] = until;
	log_printf("notify: %ld snoozed\n", (long)id);
}

void notify_tick(uint32_t now)
{
	for (unsigned i = 0; i < asides;) {
		if ((int32_t)(now - aside_until[i]) < 0)
			i++;
		else
			bring_back(i, now);
	}
}

uint32_t notify_get_serial(void)
{
	return serial;
}
