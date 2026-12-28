#include <errno.h>
#include <string.h>
#include "xpro_proto.h"

uint16_t xpro_crc16(const uint8_t *p, unsigned n)
{
	uint16_t c = 0;
	while (n--) {
		c ^= (uint16_t)(*p++ << 8);
		for (int i = 0; i < 8; i++)
			c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
	}
	return c;
}

unsigned xpro_encode(uint8_t frame[XPRO_FRAME], uint8_t svc, uint8_t cmd, const uint8_t *payload,
		     unsigned len)
{
	if (len > XPRO_PAYLOAD_MAX)
		return 0;
	unsigned body = len + 3;
	memset(frame, 0, XPRO_FRAME);
	frame[0] = XPRO_TO_HUB;
	frame[1] = XPRO_SOF;
	frame[2] = (uint8_t)(body >> 8);
	frame[3] = (uint8_t)body;
	frame[4] = XPRO_SINGLE;
	frame[5] = svc;
	frame[6] = cmd;
	if (len)
		memcpy(frame + 7, payload, len);
	uint16_t c = xpro_crc16(frame + 1, body + 3);
	frame[XPRO_HEADER + body] = (uint8_t)(c >> 8);
	frame[XPRO_HEADER + body + 1] = (uint8_t)c;
	return XPRO_FRAME;
}

static int bad(const char **why, const char *what)
{
	if (why)
		*why = what;
	return XPRO_BAD;
}

int xpro_decode(const uint8_t frame[XPRO_FRAME], struct xpro_frame *f, const char **why)
{
	if ((frame[0] & 0xf0) != (XPRO_TO_AP & 0xf0) || frame[1] != XPRO_SOF)
		return bad(why, "header");
	unsigned len = (unsigned)frame[2] << 8 | frame[3];
	if (len < 2 || len > XPRO_BODY_MAX)
		return bad(why, "length");
	uint16_t c = (uint16_t)(frame[XPRO_HEADER + len] << 8 | frame[XPRO_HEADER + len + 1]);
	if (xpro_crc16(frame + 1, len + 3) != c)
		return bad(why, "crc");
	const uint8_t *b = frame + XPRO_HEADER;
	f->ctrl = b[0] & 3;
	f->fsn = 0;
	f->svc = f->cmd = 0;
	unsigned head = f->ctrl == XPRO_SINGLE ? 3 : f->ctrl == XPRO_FIRST ? 4 : 2;
	if (len < head)
		return bad(why, "length");
	if (f->ctrl != XPRO_SINGLE)
		f->fsn = b[1];
	if (f->ctrl == XPRO_SINGLE || f->ctrl == XPRO_FIRST) {
		f->svc = b[head - 2];
		f->cmd = b[head - 1];
	}
	f->data = b + head;
	f->len = len - head;
	return XPRO_OK;
}

int xpro_rx_feed(struct xpro_rx *rx, const uint8_t frame[XPRO_FRAME], const char **why)
{
	struct xpro_frame f;
	if (xpro_decode(frame, &f, why) != XPRO_OK) {
		rx->started = false;
		return XPRO_BAD;
	}
	if (f.ctrl == XPRO_SINGLE || f.ctrl == XPRO_FIRST) {
		if (f.ctrl == XPRO_FIRST && f.fsn != 0) {
			rx->started = false;
			return bad(why, "sequence");
		}
		rx->svc = f.svc;
		rx->cmd = f.cmd;
		rx->len = 0;
		rx->fsn = 0;
	} else if (!rx->started || f.fsn != rx->fsn || f.fsn >= XPRO_FRAMES_MAX) {
		rx->started = false;
		return bad(why, "sequence");
	}
	if (rx->len + f.len > XPRO_MESSAGE_MAX) {
		rx->started = false;
		return bad(why, "too long");
	}
	memcpy(rx->data + rx->len, f.data, f.len);
	rx->len += f.len;
	rx->fsn++;
	rx->started = f.ctrl == XPRO_FIRST || f.ctrl == XPRO_MIDDLE;
	return rx->started ? XPRO_MORE : XPRO_OK;
}

unsigned xpro_put_len(uint8_t *p, unsigned len)
{
	if (len < 0x80) {
		p[0] = (uint8_t)len;
		return 1;
	}
	if (len < 0x4000) {
		p[0] = (uint8_t)(0x80 | len >> 7);
		p[1] = len & 0x7f;
		return 2;
	}
	p[0] = (uint8_t)(0x80 | len >> 14);
	p[1] = (uint8_t)(0x80 | ((len >> 7) & 0x7f));
	p[2] = len & 0x7f;
	return 3;
}

int xpro_get_len(const uint8_t *p, unsigned n, unsigned *len)
{
	unsigned v = 0;
	for (unsigned i = 0; i < n && i < 3; i++) {
		v = v << 7 | (p[i] & 0x7f);
		if (!(p[i] & 0x80)) {
			*len = v;
			return (int)i + 1;
		}
	}
	return -EINVAL;
}

bool xpro_tlv_next(const uint8_t **p, const uint8_t *end, struct xpro_tlv *t)
{
	const uint8_t *q = *p;
	if (q >= end)
		return false;
	unsigned len;
	int k = xpro_get_len(q + 1, (unsigned)(end - q - 1), &len);
	if (k < 0 || len > (unsigned)(end - q - 1 - k))
		return false;
	t->tag = q[0];
	t->len = len;
	t->value = q + 1 + k;
	*p = t->value + len;
	return true;
}

static void put_be(uint8_t *p, uint32_t v, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		p[i] = (uint8_t)(v >> (8 * (n - 1 - i)));
}

unsigned xpro_version_request(uint8_t *out)
{
	out[0] = XPRO_TAG_VERSION;
	out[1] = 0;
	return 2;
}

unsigned xpro_time_request(uint8_t *out, uint32_t secs, uint16_t zone)
{
	out[0] = 1;
	out[1] = 4;
	put_be(out + 2, secs, 4);
	out[6] = 2;
	out[7] = 2;
	put_be(out + 8, zone, 2);
	return 10;
}

/* The sensor and an option of 0 in tags 2 and 3, any more TLVs after,
 * all in the container. */
static unsigned sensor_request(uint8_t *out, uint8_t sensor, const uint8_t *more, unsigned n)
{
	uint8_t in[6 + 2 + 255] = { 2, 1, sensor, 3, 1, 0 };
	if (n)
		memcpy(in + 6, more, n);
	out[0] = XPRO_TAG_CONTAINER;
	unsigned k = 1 + xpro_put_len(out + 1, 6 + n);
	memcpy(out + k, in, 6 + n);
	return k + 6 + n;
}

unsigned xpro_sensor_request(uint8_t *out, uint8_t sensor)
{
	return sensor_request(out, sensor, NULL, 0);
}

unsigned xpro_activate_request(uint8_t *out, uint8_t sensor, uint8_t option)
{
	const uint8_t more[] = { 4, 1, option };
	return sensor_request(out, sensor, more, sizeof more);
}

unsigned xpro_batch_request(uint8_t *out, uint8_t sensor, uint32_t period_ms, uint32_t timeout_ms)
{
	uint8_t more[12] = { 4, 4, 0, 0, 0, 0, 5, 4 };
	put_be(more + 2, period_ms, 4);
	put_be(more + 8, timeout_ms, 4);
	return sensor_request(out, sensor, more, sizeof more);
}

unsigned xpro_parameter_request(uint8_t *out, uint8_t sensor, const uint8_t *v, uint8_t len)
{
	uint8_t more[2 + 255] = { 4, len };
	memcpy(more + 2, v, len);
	return sensor_request(out, sensor, more, 2u + len);
}

unsigned xpro_ulpm_request(uint8_t *out, uint8_t style, uint8_t depth, uint16_t width,
			   uint16_t height, uint16_t off_mv, uint16_t low_mv)
{
	uint8_t *t = out + 2;
	t[0] = 2;
	t[1] = 1;
	t[2] = style;
	t[3] = 3;
	t[4] = 1;
	t[5] = depth;
	const uint16_t v[4] = { width, height, off_mv, low_mv };
	for (unsigned i = 0; i < 4; i++) {
		t[6 + 4 * i] = (uint8_t)(4 + i);
		t[7 + 4 * i] = 2;
		put_be(t + 8 + 4 * i, v[i], 2);
	}
	out[0] = XPRO_TAG_CONTAINER;
	out[1] = 22;
	return 24;
}

int64_t xpro_result(const uint8_t *p, unsigned n)
{
	const uint8_t *end = p + n;
	struct xpro_tlv t;
	while (xpro_tlv_next(&p, end, &t)) {
		if (t.tag == XPRO_TAG_RESULT && t.len == 4)
			return (int64_t)((uint32_t)t.value[0] << 24 | (uint32_t)t.value[1] << 16 |
					 (uint32_t)t.value[2] << 8 | t.value[3]);
		if (t.tag == XPRO_TAG_CONTAINER) {
			int64_t r = xpro_result(t.value, t.len);
			if (r >= 0)
				return r;
		}
	}
	return -1;
}

bool xpro_version(const uint8_t *p, unsigned n, char *out, unsigned max)
{
	if (!max)
		return false;
	const uint8_t *end = p + n;
	struct xpro_tlv t;
	while (xpro_tlv_next(&p, end, &t))
		if (t.tag == XPRO_TAG_VERSION) {
			unsigned k = t.len < max - 1 ? t.len : max - 1;
			memcpy(out, t.value, k);
			out[k] = 0;
			return true;
		}
	return false;
}

/* The sensor and its status are taken from where the vendor's daemon
 * takes them, whatever their tags. */
bool xpro_report(const uint8_t *p, unsigned n, struct xpro_report *r)
{
	unsigned len;
	if (n < 8)
		return false;
	int k = xpro_get_len(p + 7, n - 7, &len);
	if (k < 0 || len > n - 7 - (unsigned)k)
		return false;
	r->sensor = p[2];
	r->status = p[5];
	r->data = p + 7 + k;
	r->len = len;
	return true;
}

/* The vendor's daemon reads the first byte only, and reports the watch
 * on the body when it is 0. */
int xpro_wear(const struct xpro_report *r)
{
	return r->len ? !r->data[0] : -1;
}

static float le_float(const uint8_t *p)
{
	uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
		     (uint32_t)p[3] << 24;
	float f;
	memcpy(&f, &v, sizeof f);
	return f;
}

int xpro_flp(const uint8_t rec[XPRO_FLP_RECORD], struct xpro_fix *f)
{
	if (rec[0] != XPRO_FLP_FIX)
		return rec[0] == XPRO_FLP_SATELLITES ? XPRO_FLP_SATELLITES : -EINVAL;
	f->passed = rec[1];
	f->lat = le_float(rec + 4);
	f->lon = le_float(rec + 8);
	f->speed = le_float(rec + 12);
	f->accuracy = le_float(rec + 16);
	f->time = (uint32_t)rec[20] | (uint32_t)rec[21] << 8 | (uint32_t)rec[22] << 16 |
		  (uint32_t)rec[23] << 24;
	f->altitude = le_float(rec + 24);
	f->heading = le_float(rec + 28);
	return XPRO_FLP_FIX;
}

unsigned xpro_flp_satellites(const uint8_t rec[XPRO_FLP_RECORD], unsigned *system)
{
	*system = rec[4];
	return rec[5];
}

bool xpro_pressure(const struct xpro_report *r, int32_t *p)
{
	if (r->len < 4)
		return false;
	uint32_t pa = (uint32_t)r->data[0] | (uint32_t)r->data[1] << 8 |
		      (uint32_t)r->data[2] << 16 | (uint32_t)r->data[3] << 24;
	if (pa < 26000 || pa > 126000)
		return false;
	*p = (int32_t)(pa * 1024 / 25);
	return true;
}
