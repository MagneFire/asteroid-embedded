#include <string.h>
#include "ssp_proto.h"

#define SSP_TIME 4
#define BIG_SIZE 9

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

unsigned ssp_sample_size(uint8_t sensor)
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

bool ssp_lib_motion(const uint8_t *data, unsigned len)
{
	return len == 4 && data[0] == 1 && data[1] == 1 && data[2] == SSP_LIB_MOTION;
}

bool ssp_cal_parse(const uint8_t *p, unsigned n, int16_t v[3])
{
	if (n < 6)
		return false;
	for (int k = 0; k < 3; k++)
		v[k] = (int16_t)get16(p + 2 * k);
	return true;
}
