#include <errno.h>
#include <string.h>
#include "proto.h"

#define VARINT          0
#define FIXED64         1
#define BYTES           2
#define FIXED32         5
#define BATTERY_CMD     17
#define OOBE_DONE       1
#define BOOT_COMPLETED  2
#define RESET_PIN       (1u << 0)
#define RESET_POWER_ON  (1u << 1)
#define RESET_BROWN_OUT (1u << 2)
#define RESET_DEBUGGER  (1u << 5)
#define RESET_WATCHDOG  (1u << 6)

struct reader {
	const uint8_t *pos, *end;
	bool bad;
};

struct field {
	unsigned num, type;
	uint64_t value;
	const uint8_t *bytes;
	unsigned len;
};

struct writer {
	uint8_t *buf;
	unsigned len, cap;
	bool full;
};

uint32_t proto_zigzag(int32_t v)
{
	return (uint32_t)v << 1 ^ (uint32_t)(v >> 31);
}

int32_t proto_unzigzag(uint32_t v)
{
	return (int32_t)(v >> 1 ^ (0u - (v & 1)));
}

static bool varint(struct reader *r, uint64_t *v)
{
	*v = 0;
	for (unsigned shift = 0; shift < 64 && r->pos < r->end; shift += 7) {
		uint8_t b = *r->pos++;
		*v |= (uint64_t)(b & 0x7f) << shift;
		if (!(b & 0x80))
			return true;
	}
	return false;
}

static bool read_field(struct reader *r, struct field *f);

/* The next field, false at the end or at something malformed, which
 * also sets bad. */
static bool next(struct reader *r, struct field *f)
{
	if (r->pos >= r->end)
		return false;
	if (read_field(r, f))
		return true;
	r->bad = true;
	return false;
}

static bool read_field(struct reader *r, struct field *f)
{
	uint64_t key;
	if (!varint(r, &key))
		return false;
	f->num = (unsigned)(key >> 3);
	f->type = (unsigned)(key & 7);
	f->value = 0;
	f->bytes = NULL;
	f->len = 0;
	switch (key & 7) {
	case VARINT:
		return varint(r, &f->value);
	case BYTES:
		if (!varint(r, &f->value) || f->value > (uint64_t)(r->end - r->pos))
			return false;
		f->bytes = r->pos;
		f->len = (unsigned)f->value;
		r->pos += f->len;
		return true;
	case FIXED64:
	case FIXED32: {
		unsigned n = (key & 7) == FIXED64 ? 8 : 4;
		if ((unsigned)(r->end - r->pos) < n)
			return false;
		for (unsigned i = n; i--;)
			f->value = f->value << 8 | r->pos[i];
		r->pos += n;
		return true;
	}
	default:
		return false;
	}
}

static struct reader reader(const uint8_t *p, unsigned n)
{
	return (struct reader){ p, p + n, false };
}

static bool time_get(const uint8_t *p, unsigned n, unsigned time_field, struct proto_time *t)
{
	struct reader r = reader(p, n);
	struct field f;
	while (next(&r, &f))
		if (f.num == time_field && f.type == VARINT)
			t->time = (int32_t)(uint32_t)f.value;
		else if (f.num == 3 && f.type == VARINT)
			t->zone_min = proto_unzigzag((uint32_t)f.value);
	return !r.bad;
}

int proto_mode_of(unsigned id)
{
	return id == PROTO_NORMAL    ? PROTO_MODE_NORMAL :
	       id == PROTO_WRISTBAND ? PROTO_MODE_WRISTBAND :
	       id == PROTO_POWER_OFF ? PROTO_MODE_POWER_OFF :
				       -1;
}

bool proto_work_mode(const uint8_t *p, unsigned n, unsigned *mode, struct proto_time *t)
{
	struct reader r = reader(p, n);
	struct field f;
	bool ok = true;
	*mode = 0;
	*t = (struct proto_time){ 0, 0 };
	while (ok && next(&r, &f))
		if (f.num == 1 && f.type == VARINT)
			*mode = (unsigned)f.value;
		else if (f.num == 2 && f.bytes)
			ok = time_get(f.bytes, f.len, 1, t);
	return ok && !r.bad;
}

int proto_battery(const uint8_t *p, unsigned n)
{
	struct reader r = reader(p, n);
	struct field f;
	uint64_t cmd = 0;
	int capacity = -1;
	bool ok = true;
	while (ok && next(&r, &f))
		if (f.num == 1 && f.type == VARINT)
			cmd = f.value;
		else if (f.num == 15 && f.bytes) {
			struct reader b = reader(f.bytes, f.len);
			struct field g;
			capacity = 0;
			while (next(&b, &g))
				if (g.num == 2 && g.type == VARINT)
					capacity = g.value > 100 ? 100 : (int)g.value;
			ok = !b.bad;
		}
	return ok && !r.bad && cmd == BATTERY_CMD ? capacity : -1;
}

bool proto_boot(const uint8_t *p, unsigned n, struct proto_time *t)
{
	struct reader r = reader(p, n);
	struct field f;
	bool ok = true;
	*t = (struct proto_time){ 0, 0 };
	while (ok && next(&r, &f))
		if (f.num == 3 && f.bytes)
			ok = time_get(f.bytes, f.len, 1, t);
	return ok && !r.bad;
}

static void put_byte(struct writer *w, uint8_t b)
{
	if (w->len < w->cap)
		w->buf[w->len++] = b;
	else
		w->full = true;
}

static void put_varint(struct writer *w, uint64_t v)
{
	do {
		put_byte(w, (uint8_t)((v & 0x7f) | (v > 0x7f ? 0x80 : 0)));
		v >>= 7;
	} while (v);
}

static void put_int(struct writer *w, unsigned num, int64_t v)
{
	if (!v)
		return;
	put_varint(w, (uint64_t)num << 3 | VARINT);
	put_varint(w, (uint64_t)v);
}

static void put_bytes(struct writer *w, unsigned num, const uint8_t *p, unsigned n)
{
	put_varint(w, (uint64_t)num << 3 | BYTES);
	put_varint(w, n);
	for (unsigned i = 0; i < n; i++)
		put_byte(w, p[i]);
}

static void put_fixed(struct writer *w, unsigned num, uint64_t v, unsigned n)
{
	put_varint(w, (uint64_t)num << 3 | (n == 8 ? FIXED64 : FIXED32));
	for (unsigned i = 0; i < n; i++, v >>= 8)
		put_byte(w, (uint8_t)v);
}

int proto_reply_put(uint8_t *out, unsigned cap, const struct proto_reply *r)
{
	struct writer w = { out, 0, cap, false };
	put_int(&w, 1, r->mode);
	put_int(&w, 3, r->last_mode);
	if (r->time.time) {
		uint8_t t[16];
		struct writer tw = { t, 0, sizeof t, false };
		put_int(&tw, 2, r->time.time);
		put_int(&tw, 3, proto_zigzag(r->time.zone_min));
		put_bytes(&w, 4, t, tw.len);
	}
	put_int(&w, 5, r->reboot);
	put_int(&w, 15, r->ae_proto);
	unsigned n = (unsigned)strnlen(r->build, sizeof r->build - 1);
	if (n)
		put_bytes(&w, 16, (const uint8_t *)r->build, n);
	return w.full ? -ENOMEM : (int)w.len;
}

bool proto_is_power_up(uint32_t reset_status)
{
	return reset_status & (RESET_POWER_ON | RESET_BROWN_OUT);
}

bool proto_is_pin_reset(uint32_t reset_status)
{
	return reset_status & RESET_PIN;
}

unsigned proto_reboot_reason(uint32_t st, bool faulted)
{
	if ((st & RESET_WATCHDOG) || faulted)
		return PROTO_REBOOT_FAULT;
	if (st & RESET_PIN)
		return PROTO_REBOOT_PIN;
	if (st & RESET_DEBUGGER)
		return PROTO_REBOOT_DEBUG;
	return PROTO_REBOOT_OTHER;
}

static bool sns_payload(const uint8_t *p, unsigned n, struct proto_sns_cmd *c)
{
	struct reader r = reader(p, n);
	struct field f;
	while (next(&r, &f))
		if (f.num == 1 && f.type == FIXED32)
			c->handle = (uint32_t)f.value;
		else if (f.num == 2 && f.type == VARINT)
			c->enable = f.value != 0;
		else if (f.num == 2 && f.type == FIXED64)
			c->period_ns = f.value;
		else if (f.num == 3 && f.type == FIXED64)
			*(c->op == PROTO_SNS_BATCH ? &c->latency_ns : &c->time_ns) = f.value;
	return !r.bad;
}

bool proto_sns_cmd(const uint8_t *p, unsigned n, struct proto_sns_cmd *c)
{
	struct reader r = reader(p, n);
	struct field f;
	const uint8_t *body = NULL;
	unsigned len = 0;
	*c = (struct proto_sns_cmd){ 0 };
	while (next(&r, &f))
		if (f.num == 1 && f.type == VARINT)
			c->op = (unsigned)f.value;
		else if (f.num >= 2 && f.num <= 5 && f.bytes) {
			body = f.bytes;
			len = f.len;
		}
	return !r.bad && body && sns_payload(body, len, c);
}

uint32_t proto_float_bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, sizeof u);
	return u;
}

unsigned proto_sns_report(uint8_t *out, unsigned cap, const struct proto_sns_event *e, unsigned n)
{
	struct writer w = { out, 0, cap, false };
	/* Required by the HAL's decoder, which presets it to 1 and does
	 * not read it. */
	put_varint(&w, 1 << 3 | VARINT);
	put_varint(&w, 1);
	for (unsigned i = 0; i < n; i++) {
		uint8_t vec[20], raw[22], ev[PROTO_SNS_EVENT_LEN];
		struct writer vw = { vec, 0, sizeof vec, false },
			      rw = { raw, 0, sizeof raw, false }, ew = { ev, 0, sizeof ev, false };
		/* Required, so a status of 0 is written too. */
		if (e[i].handle == PROTO_SNS_HEART_RATE) {
			put_fixed(&vw, 1, e[i].word[0], 4);
			put_varint(&vw, 2 << 3 | VARINT);
			put_varint(&vw, proto_zigzag((int32_t)e[i].word[1]));
			put_bytes(&rw, 3, vec, vw.len);
		} else {
			for (unsigned k = 0; k < 4; k++)
				put_fixed(&vw, k + 1, e[i].word[k], 4);
			put_bytes(&rw, 1, vec, vw.len);
		}
		put_fixed(&ew, 1, e[i].handle, 4);
		put_fixed(&ew, 2, e[i].time_ns, 8);
		put_bytes(&ew, e[i].handle == PROTO_SNS_HEART_RATE ? 4 : 3, raw, rw.len);
		put_bytes(&w, 2, ev, ew.len);
	}
	return w.full ? 0 : w.len;
}

static void put_time(struct writer *w, unsigned num, unsigned time_field,
		     const struct proto_time *t)
{
	uint8_t b[16];
	struct writer tw = { b, 0, sizeof b, false };
	put_int(&tw, time_field, t->time);
	put_int(&tw, 3, proto_zigzag(t->zone_min));
	put_bytes(w, num, b, tw.len);
}

int proto_work_mode_put(uint8_t *out, unsigned cap, unsigned mode, const struct proto_time *t)
{
	struct writer w = { out, 0, cap, false };
	put_int(&w, 1, mode);
	put_time(&w, 2, 1, t);
	return w.full ? -ENOMEM : (int)w.len;
}

int proto_battery_put(uint8_t *out, unsigned cap, unsigned percent)
{
	struct writer w = { out, 0, cap, false };
	uint8_t b[8];
	struct writer bw = { b, 0, sizeof b, false };
	put_int(&bw, 2, percent > 100 ? 100 : percent);
	put_int(&w, 1, BATTERY_CMD);
	put_bytes(&w, 15, b, bw.len);
	return w.full ? -ENOMEM : (int)w.len;
}

int proto_oobe_put(uint8_t *out, unsigned cap)
{
	struct writer w = { out, 0, cap, false };
	put_int(&w, 1, OOBE_DONE);
	return w.full ? -ENOMEM : (int)w.len;
}

int proto_boot_put(uint8_t *out, unsigned cap, const struct proto_time *t)
{
	struct writer w = { out, 0, cap, false };
	uint8_t oobe[4];
	int n = proto_oobe_put(oobe, sizeof oobe);
	put_int(&w, 1, BOOT_COMPLETED);
	put_bytes(&w, 2, oobe, (unsigned)n);
	put_time(&w, 3, 1, t);
	return w.full ? -ENOMEM : (int)w.len;
}

bool proto_reply_get(const uint8_t *p, unsigned n, struct proto_reply *r)
{
	struct reader rd = reader(p, n);
	struct field f;
	bool ok = true;
	*r = (struct proto_reply){ 0 };
	while (ok && next(&rd, &f))
		if (f.num == 1 && f.type == VARINT)
			r->mode = (unsigned)f.value;
		else if (f.num == 3 && f.type == VARINT)
			r->last_mode = (unsigned)f.value;
		else if (f.num == 4 && f.bytes)
			ok = time_get(f.bytes, f.len, 2, &r->time);
		else if (f.num == 5 && f.type == VARINT)
			r->reboot = (unsigned)f.value;
		else if (f.num == 15 && f.type == VARINT)
			r->ae_proto = (unsigned)f.value;
		else if (f.num == 16 && f.bytes) {
			unsigned k = f.len < sizeof r->build ? f.len : sizeof r->build - 1;
			memcpy(r->build, f.bytes, k);
			r->build[k] = 0;
		}
	return ok && !rd.bad;
}

int proto_sns_cmd_put(uint8_t *out, unsigned cap, const struct proto_sns_cmd *c)
{
	uint8_t b[32];
	struct writer w = { out, 0, cap, false }, bw = { b, 0, sizeof b, false };
	unsigned field;
	put_fixed(&bw, 1, c->handle, 4);
	if (c->op == PROTO_SNS_ACTIVATE) {
		field = 5;
		put_varint(&bw, 2 << 3 | VARINT);
		put_varint(&bw, c->enable);
		put_fixed(&bw, 3, c->time_ns, 8);
	} else if (c->op == PROTO_SNS_BATCH) {
		field = 4;
		put_fixed(&bw, 2, c->period_ns, 8);
		put_fixed(&bw, 3, c->latency_ns, 8);
	} else if (c->op == PROTO_SNS_FLUSH)
		field = 3;
	else
		return -EINVAL;
	put_int(&w, 1, c->op);
	put_bytes(&w, field, b, bw.len);
	return w.full ? -ENOMEM : (int)w.len;
}

/* SensorsRawData's vector (four words) or scalar, or SensorsCustData's
 * heart rate. */
static bool event_data(const uint8_t *p, unsigned n, bool custom, struct proto_sns_event *e)
{
	struct reader r = reader(p, n);
	struct field f;
	bool ok = true;
	while (ok && next(&r, &f)) {
		if (!custom && f.num == 1 && f.bytes) {
			struct reader v = reader(f.bytes, f.len);
			struct field g;
			while (next(&v, &g))
				if (g.num >= 1 && g.num <= 4 && g.type == FIXED32)
					e->word[g.num - 1] = (uint32_t)g.value;
			ok = !v.bad;
		} else if (!custom && f.num == 2 && f.type == FIXED32)
			e->word[0] = (uint32_t)f.value;
		else if (custom && f.num == 3 && f.bytes) {
			struct reader v = reader(f.bytes, f.len);
			struct field g;
			while (next(&v, &g))
				if (g.num == 1 && g.type == FIXED32)
					e->word[0] = (uint32_t)g.value;
				else if (g.num == 2 && g.type == VARINT)
					e->word[1] = (uint32_t)proto_unzigzag((uint32_t)g.value);
			ok = !v.bad;
		}
	}
	return ok && !r.bad;
}

static bool event_get(const uint8_t *p, unsigned n, struct proto_sns_event *e)
{
	struct reader r = reader(p, n);
	struct field f;
	bool ok = true;
	*e = (struct proto_sns_event){ 0 };
	while (ok && next(&r, &f))
		if (f.num == 1 && f.type == FIXED32)
			e->handle = (uint32_t)f.value;
		else if (f.num == 2 && f.type == FIXED64)
			e->time_ns = f.value;
		else if ((f.num == 3 || f.num == 4) && f.bytes)
			ok = event_data(f.bytes, f.len, f.num == 4, e);
	return ok && !r.bad;
}

int proto_sns_report_get(const uint8_t *p, unsigned n, struct proto_sns_event *e, unsigned max)
{
	struct reader r = reader(p, n);
	struct field f;
	unsigned count = 0;
	while (next(&r, &f)) {
		if (f.num != 2 || !f.bytes)
			continue;
		struct proto_sns_event ev;
		if (!event_get(f.bytes, f.len, &ev))
			return -EINVAL;
		if (count < max)
			e[count] = ev;
		count++;
	}
	return r.bad ? -EINVAL : (int)(count < max ? count : max);
}
