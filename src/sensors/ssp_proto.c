#include <string.h>
#include "ssp_proto.h"

#define SSP_TIME 4
#define BIG_SIZE 9

#define LIB_PUSH  1
#define LIB_REPLY 3

#define STEPS_FORMAT     0xc0
#define STEPS_LONG       0x80
#define STEPS_SLOTS      0xc0
#define STEPS_SHORT_SIZE 15
#define STEPS_LONG_SIZE  33
#define STEPS_SLOT_SIZE  20

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, (uint16_t)v);
	put16(p + 2, (uint16_t)(v >> 16));
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
	return get16(p) | (uint32_t)get16(p + 2) << 16;
}

void ssp_header(uint8_t out[SSP_HEADER], uint8_t cmd, uint16_t length, uint16_t options)
{
	memset(out, 0, SSP_HEADER);
	out[0] = cmd;
	put16(out + 1, length);
	put16(out + 3, options);
}

void ssp_head(const uint8_t in[SSP_HEAD], uint16_t *options, uint16_t *length)
{
	*options = get16(in);
	*length = get16(in + 2);
}

unsigned ssp_instruction(uint8_t *out, uint8_t type, const uint8_t *p, unsigned n)
{
	out[0] = type;
	if (n)
		memcpy(out + 1, p, n);
	out[n + 1] = 0;
	return n + 2;
}

void ssp_sensor_params(uint8_t out[SSP_SENSOR_PARAMS], uint32_t delay_ms, uint32_t latency_ms,
		       uint8_t flags)
{
	put32(out, delay_ms);
	put32(out + 4, latency_ms);
	out[8] = flags;
}

static unsigned ssp_sample_size(uint8_t sensor)
{
	switch (sensor) {
	case SSP_ACCEL:
	case SSP_GYRO:
		return 6;
	case SSP_HRM_RAW:
	case SSP_HRM_LIB:
		return 8;
	case SSP_HRM_RAW_FAC:
		return 36;
	default:
		return 0;
	}
}

unsigned ssp_parse(const uint8_t *p, unsigned n, ssp_event_fn fn, void *ctx)
{
	unsigned i = 0, done = 0;
	while (i < n) {
		struct ssp_event e = { .inst = p[i++] };
		unsigned len;
		switch (e.inst) {
		case SSP_INST_BYPASS:
			if (i >= n)
				return done;
			e.sensor = p[i++];
			len = ssp_sample_size(e.sensor);
			if (!len || n - i < len + SSP_TIME)
				return done;
			e.data = p + i;
			e.len = len;
			e.time_ms = get32(p + i + len);
			i += len + SSP_TIME;
			break;
		case SSP_INST_LIBRARY:
			if (n - i < 2)
				return done;
			len = get16(p + i);
			i += 2;
			if (n - i < len)
				return done;
			e.data = p + i;
			e.len = len;
			i += len;
			break;
		case SSP_INST_DEBUG:
			if (i >= n)
				return done;
			len = p[i++];
			if (!len || n - i < len)
				return done;
			e.data = p + i;
			e.len = len;
			i += len;
			break;
		case SSP_INST_BIG:
			if (n - i < BIG_SIZE)
				return done;
			e.data = p + i;
			e.len = BIG_SIZE;
			i += BIG_SIZE;
			break;
		case SSP_INST_TIME_SYNC:
		case SSP_INST_RESET:
			break;
		default:
			return done;
		}
		fn(&e, ctx);
		done = i;
	}
	return done;
}

static int16_t mg(int16_t raw)
{
	return (int16_t)((int32_t)raw * 1000 / SSP_ACCEL_PER_G);
}

void ssp_accel_mg(const uint8_t *data, int16_t v[3])
{
	for (int k = 0; k < 3; k++)
		v[k] = mg((int16_t)get16(data + 2 * k));
}

int ssp_hrm_bpm(const uint8_t *data)
{
	return (int16_t)get16(data);
}

static bool lib_starts(const uint8_t *data, unsigned len)
{
	return data[0] == 1 && (len < 2 || data[1] == LIB_PUSH || data[1] == LIB_REPLY);
}

static unsigned steps_size(const uint8_t *data, unsigned len)
{
	unsigned format = data[0] & STEPS_FORMAT;
	if (format != STEPS_SLOTS)
		return format == STEPS_LONG ? STEPS_LONG_SIZE : STEPS_SHORT_SIZE;
	/* A full batch says 21 slots but only has the one after it. */
	unsigned slots = len < 2 ? 0 : (len - 2) / STEPS_SLOT_SIZE;
	if (slots && data[1] < slots)
		slots = data[1];
	return slots ? 2 + slots * STEPS_SLOT_SIZE : 0;
}

/* The packet's size, 0 for one that is unknown or cut off. */
static unsigned lib_packet(const uint8_t *data, unsigned len, struct ssp_packet *packet)
{
	if (len < 4 || !lib_starts(data, len))
		return 0;
	*packet = (struct ssp_packet){
		.library = data[2], .reply = data[1] == LIB_REPLY, .data = data + 3, .len = 1
	};
	if (packet->library == SSP_LIB_MOTION)
		return packet->reply ? 0 : 4;
	if (packet->library != SSP_LIB_STEPS)
		return 0;
	unsigned head = packet->reply ? 4 : 3;
	if (len <= head || (packet->reply && data[3] != 1))
		return 0;
	packet->data = data + head;
	packet->len = steps_size(data + head, len - head);
	unsigned size = head + packet->len;
	if (!packet->len || size > len || (size < len && !lib_starts(data + size, len - size)))
		return 0;
	return size;
}

static bool lib_whole(const uint8_t *data, unsigned len)
{
	struct ssp_packet packet;
	unsigned done = 0, size;
	while (done < len && (size = lib_packet(data + done, len - done, &packet)))
		done += size;
	return done == len;
}

void ssp_lib_parse(const uint8_t *data, unsigned len, ssp_packet_fn handle, void *ctx)
{
	for (unsigned done = 0; done < len;) {
		struct ssp_packet packet;
		unsigned size = lib_packet(data + done, len - done, &packet);
		if (size) {
			handle(&packet, ctx);
			done += size;
			continue;
		}
		/* Bytes of an unknown packet can look like a header. */
		do
			done++;
		while (done < len && !lib_whole(data + done, len - done));
	}
}

uint32_t ssp_lib_steps(const struct ssp_packet *packet)
{
	const uint8_t *data = packet->data;
	unsigned format = data[0] & STEPS_FORMAT;
	if (format == STEPS_LONG)
		return (uint32_t)data[10] << 16 | (uint32_t)data[11] << 8 | data[12];
	if (format != STEPS_SLOTS)
		return data[4];
	uint32_t steps = 0;
	for (unsigned end = 2 + STEPS_SLOT_SIZE; end <= packet->len; end += STEPS_SLOT_SIZE)
		steps += (uint32_t)data[end - 2] << 8 | data[end - 1];
	return steps;
}

bool ssp_cal_parse(const uint8_t *p, unsigned n, int16_t v[3])
{
	if (n < 6)
		return false;
	for (int k = 0; k < 3; k++)
		v[k] = (int16_t)get16(p + 2 * k);
	return true;
}
