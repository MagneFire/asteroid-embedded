#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "lib/swd_box.h"
#include "mcu_blackbox.h"

#define CFSR    0xe000ed28u
#define HFSR    0xe000ed2cu
#define DFSR    0xe000ed30u
#define MMFAR   0xe000ed34u
#define BFAR    0xe000ed38u
#define REGS    19
#define REG_SP  13
#define REG_LR  14
#define REG_PC  15
#define REG_PSR 16
#define IPSR    0x1ffu
#define SPECIAL 20

struct out {
	char *buf;
	unsigned len, cap;
	const struct swd_link *link;
	uint32_t start_us;
	bool lost;
};

/* Once one read fails or the time is up, the rest are not tried: each
 * would wait out its own timeout on a target that does not answer. */
static bool live(struct out *o)
{
	if (!o->lost && o->link->now_us &&
	    o->link->now_us(o->link->ctx) - o->start_us >= MCU_BB_DEADLINE_US)
		o->lost = true;
	return !o->lost;
}

static int got(struct out *o, int r)
{
	if (r)
		o->lost = true;
	return r;
}

static void put(struct out *o, const char *s, size_t n)
{
	for (; n-- && o->len + 1 < o->cap; s++)
		if (*s)
			o->buf[o->len++] = *s;
	o->buf[o->len] = 0;
}

static void say(struct out *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void say(struct out *o, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(o->buf + o->len, o->cap - o->len, fmt, ap);
	va_end(ap);
	if (n > 0)
		o->len = o->len + (unsigned)n < o->cap ? o->len + (unsigned)n : o->cap - 1;
}

uint32_t mcu_bb_stack(uint32_t sp, uint32_t *from)
{
	sp &= ~3u;
	*from = sp;
	if (sp < SWD_SRAM_BASE || sp >= SWD_SRAM_END)
		return 0;
	return SWD_SRAM_END - sp < MCU_BB_STACK ? SWD_SRAM_END - sp : MCU_BB_STACK;
}

const char *mcu_bb_name(uint32_t seq)
{
	return seq % 2 ? "/mcu-crash-1.txt" : "/mcu-crash-0.txt";
}

static void stack(const struct swd_link *l, struct out *o, uint32_t sp)
{
	static uint32_t words[MCU_BB_STACK / 4];
	uint32_t from, n = mcu_bb_stack(sp, &from);
	if (!n) {
		say(o, "stack: sp %08lx is outside SRAM\n", sp);
		return;
	}
	if (!live(o)) {
		say(o, "stack: not read\n");
		return;
	}
	if (got(o, swd_read_block(l, from, words, n / 4))) {
		say(o, "stack: read failed\n");
		return;
	}
	say(o, "stack from %08lx:\n", from);
	for (uint32_t i = 0; i < n / 4; i++)
		say(o, "%s%08lx%s", i % 8 ? " " : "", words[i],
		    i % 8 == 7 || i == n / 4 - 1 ? "\n" : "");
}

/* The last MCU_BB_LOG_TAIL bytes of the console ring. */
static void log_tail(const struct swd_link *l, struct out *o, const struct swd_box *b)
{
	static uint32_t words[MCU_BB_LOG_TAIL / 4 + 2];
	uint32_t h[3], cap = b->log_console - 12;
	if (!live(o) || got(o, swd_read_block(l, b->log_base, h, 3)) || h[0] != SWD_LOG_SIG ||
	    h[1] >= cap || h[2] > cap) {
		say(o, "no log\n");
		return;
	}
	uint32_t n = h[2] < MCU_BB_LOG_TAIL ? h[2] : MCU_BB_LOG_TAIL, from = (h[1] + cap - n) % cap;
	while (n) {
		uint32_t seg = n < cap - from ? n : cap - from, at = b->log_base + 12 + from,
			 lo = at & ~3u;
		if (!live(o) || got(o, swd_read_block(l, lo, words, (at + seg - lo + 3) / 4))) {
			say(o, "\nlog: read failed\n");
			return;
		}
		put(o, (const char *)words + (at - lo), seg);
		from = (from + seg) % cap;
		n -= seg;
	}
}

/* Where our firmware's fault record puts the fault: the line after its
 * header is "<kind> pc=<hex> lr=<hex> sp=<hex> ...". */
struct at {
	bool have;
	char kind[16];
	uint32_t pc, lr, sp;
};

#define REC_LINE 200

struct rec {
	struct out *out;
	char line[REC_LINE];
	unsigned len;
};

static void rec_sink(const char *s, size_t n, void *ctx)
{
	struct rec *r = ctx;
	put(r->out, s, n);
	for (; n-- && r->len + 1 < sizeof r->line; s++)
		r->line[r->len++] = *s;
	r->line[r->len] = 0;
}

static bool hex_after(const char *s, const char *key, uint32_t *v)
{
	size_t k = strlen(key);
	for (; *s; s++)
		if (!strncmp(s, key, k)) {
			char *end;
			*v = (uint32_t)strtoul(s + k, &end, 16);
			return end != s + k;
		}
	return false;
}

static void record_at(const char *s, struct at *a)
{
	const char *nl = strchr(s, '\n');
	if (strncmp(s, "====", 4) || !nl)
		return;
	char line[REC_LINE];
	size_t n = 0, k = 0;
	for (s = nl + 1; s[n] && s[n] != '\n'; n++)
		line[n] = s[n];
	line[n] = 0;
	while (k < n && line[k] != ' ')
		k++;
	if (!k || k >= sizeof a->kind || !hex_after(line, " pc=", &a->pc) ||
	    !hex_after(line, " lr=", &a->lr) || !hex_after(line, " sp=", &a->sp))
		return;
	memcpy(a->kind, line, k);
	a->kind[k] = 0;
	a->have = true;
}

/* A line put after the first, the end of the text cut for it. */
static void insert(struct out *o, const char *s)
{
	char *nl = strchr(o->buf, '\n');
	unsigned at = nl ? (unsigned)(nl - o->buf) + 1 : o->len, n = (unsigned)strlen(s);
	if (at + n + 1 > o->cap)
		return;
	unsigned tail = o->len - at < o->cap - 1 - at - n ? o->len - at : o->cap - 1 - at - n;
	memmove(o->buf + at + n, o->buf + at, tail);
	memcpy(o->buf + at, s, n);
	o->len = at + n + tail;
	o->buf[o->len] = 0;
}

static void box(const struct swd_link *l, struct out *o, struct at *a)
{
	static uint32_t rec[SWD_LOG_RECORD / 4];
	struct rec r = { o, "", 0 };
	struct swd_box b = { 0 };
	if (!live(o)) {
		say(o, "box: not read\n");
		return;
	}
	const char *why = swd_box_read(l, &b);
	if (why) {
		say(o, "box: %s (magic %08lx)\n", why, b.magic);
		return;
	}
	say(o, "--- fault record:\n");
	why = live(o) ? swd_box_log(l, &b, true, rec, rec_sink, &r) : "not read";
	if (why)
		say(o, "%s\n", why);
	else if (a)
		record_at(r.line, a);
	say(o, "\n--- log, last %u bytes:\n", MCU_BB_LOG_TAIL);
	log_tail(l, o, &b);
}

int mcu_bb_capture(const struct swd_link *l, const char *why, uint32_t seq, char *text,
		   unsigned cap, char *line, unsigned line_cap)
{
	static const char *const names[REGS] = { "r0", "r1", "r2",   "r3",  "r4",  "r5",  "r6",
						 "r7", "r8", "r9",   "r10", "r11", "r12", "sp",
						 "lr", "pc", "xpsr", "msp", "psp" };

	static const struct {
		const char *name;
		uint32_t addr;
	} faults[] = { { "cfsr", CFSR },
		       { "hfsr", HFSR },
		       { "dfsr", DFSR },
		       { "mmfar", MMFAR },
		       { "bfar", BFAR } };
	struct out o = { text, 0, cap, l, l->now_us ? l->now_us(l->ctx) : 0, false };
	uint32_t r[REGS] = { 0 }, f[ARRAY_SIZE(faults)] = { 0 }, special = 0;
	text[0] = 0;
	if (got(&o, swd_halt(l))) {
		snprintf(line, line_cap, "mcu: %s, the core would not halt", why);
		return SWD_ERR_LINK;
	}
	say(&o, "mcu %s, capture %lu\n", why, seq);
	bool ok = true;
	for (unsigned i = 0; i < REGS; i++)
		ok = ok && live(&o) && !got(&o, swd_reg_read(l, i, &r[i]));
	ok = ok && live(&o) && !got(&o, swd_reg_read(l, SPECIAL, &special));
	if (ok) {
		for (unsigned i = 0; i < REGS; i++)
			say(&o, "%-5s %08lx%s", names[i], r[i],
			    i % 4 == 3 || i == REGS - 1 ? "\n" : "  ");
		say(&o, "control %02lx faultmask %lu basepri %02lx primask %lu\n",
		    special >> 24 & 0xff, special >> 16 & 1, special >> 8 & 0xff, special & 1);
	} else
		say(&o, "registers: read failed\n");
	for (unsigned i = 0; i < ARRAY_SIZE(faults); i++)
		if (!live(&o) || got(&o, swd_read(l, faults[i].addr, &f[i])))
			say(&o, "%s: read failed\n", faults[i].name);
		else
			say(&o, "%-5s %08lx%s", faults[i].name, f[i],
			    i == ARRAY_SIZE(faults) - 1 ? "\n" : "  ");
	/* Halted in a handler, the registers are the handler's: the place
	 * of the fault is in our firmware's record. */
	struct at at = { 0 };
	box(l, &o, ok && (r[REG_PSR] & IPSR) ? &at : NULL);
	uint32_t from;
	if (at.have) {
		char head[96];
		snprintf(head, sizeof head,
			 "%s at pc=%08lx lr=%08lx sp=%08lx, halted in its handler\n", at.kind,
			 at.pc, at.lr, at.sp);
		insert(&o, head);
	}
	if (at.have && mcu_bb_stack(at.sp, &from))
		stack(l, &o, at.sp);
	else if (ok)
		stack(l, &o, r[REG_SP]);
	char kind[24] = "";
	if (at.have)
		snprintf(kind, sizeof kind, " (%s)", at.kind);
	else
		at = (struct at){ false, "", r[REG_PC], r[REG_LR], r[REG_SP] };
	snprintf(line, line_cap,
		 "mcu: %s%s, pc=%08lx lr=%08lx sp=%08lx cfsr=%08lx hfsr=%08lx, saved in %s", why,
		 kind, at.pc, at.lr, at.sp, f[0], f[1], mcu_bb_name(seq));
	return (int)o.len;
}
