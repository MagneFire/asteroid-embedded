#include <stdio.h>
#include <string.h>
#include "check.h"
#include "sensors/ssp_proto.h"

struct seen {
	unsigned n;
	struct ssp_event e[8];
};

static void note(const struct ssp_event *e, void *ctx)
{
	struct seen *s = ctx;
	if (s->n < 8)
		s->e[s->n] = *e;
	s->n++;
}

static void messages(void)
{
	uint8_t h[SSP_HEADER];
	const uint8_t want[SSP_HEADER] = { 0xa1, 11, 0, 1, 0 };
	ssp_header(h, SSP_SENSOR_ADD, 11, SSP_AP_WRITE);
	CHECK(!memcmp(h, want, sizeof h));

	uint16_t options, length;
	ssp_head((const uint8_t[]){ 2, 0, 0x34, 0x12 }, &options, &length);
	CHECK(options == SSP_HUB_WRITE && length == 0x1234);

	uint8_t p[SSP_SENSOR_PARAMS], out[16];
	ssp_sensor_params(p, 40, 10000, SSP_BATCH_WAKE);
	memset(out, 0xff, sizeof out);
	const uint8_t add[11] = { 0, 40, 0, 0, 0, 0x10, 0x27, 0, 0, 2, 0 };
	CHECK(ssp_instruction(out, SSP_ACCEL, p, sizeof p) == 11 && !memcmp(out, add, 11));
	CHECK(out[11] == 0xff);
	memset(out, 0xff, sizeof out);
	const uint8_t remove[6] = { 20, 40, 0, 0, 0, 0 };
	CHECK(ssp_instruction(out, SSP_HRM_LIB, p, 4) == 6 && !memcmp(out, remove, 6));
	CHECK(ssp_instruction(out, SSP_LIB_MOTION, NULL, 0) == 2 && out[0] == 8 && out[1] == 0);
}

struct packets {
	unsigned count;
	struct ssp_packet list[8];
};

static void keep(const struct ssp_packet *packet, void *ctx)
{
	struct packets *packets = ctx;
	if (packets->count < 8)
		packets->list[packets->count] = *packet;
	packets->count++;
}

/* The copy lets the sanitizer see a read past the end. */
static struct packets walk(const uint8_t *data, unsigned len)
{
	static uint8_t copy[1024];
	uint8_t *end = copy + sizeof copy - len;
	memcpy(end, data, len);
	struct packets packets = { 0 };
	ssp_lib_parse(end, len, keep, &packets);
	return packets;
}

static const uint8_t frame[] = {
	SSP_INST_RESET,
	SSP_INST_BYPASS,
	SSP_ACCEL,
	0x00,
	0x10,
	0x00,
	0xf0,
	0x00,
	0x08,
	0x10,
	0x27,
	0,
	0,
	SSP_INST_DEBUG,
	2,
	'h',
	'i',
	SSP_INST_LIBRARY,
	4,
	0,
	1,
	1,
	SSP_LIB_MOTION,
	0,
	SSP_INST_BYPASS,
	SSP_HRM_LIB,
	72,
	0,
	0x41,
	0x03,
	0xfe,
	0xff,
	0xff,
	0xff,
	1,
	2,
	3,
	4,
	SSP_INST_TIME_SYNC,
};

static void frames(void)
{
	struct seen s = { 0 };
	CHECK(ssp_parse(frame, sizeof frame, note, &s) == sizeof frame && s.n == 6);
	CHECK(s.e[0].inst == SSP_INST_RESET);
	int16_t v[3];
	CHECK(s.e[1].sensor == SSP_ACCEL && s.e[1].len == 6 && s.e[1].time_ms == 10000);
	ssp_accel_mg(s.e[1].data, v);
	CHECK(v[0] == 1000 && v[1] == -1000 && v[2] == 500);
	CHECK(s.e[2].inst == SSP_INST_DEBUG && s.e[2].len == 2 && !memcmp(s.e[2].data, "hi", 2));
	CHECK(s.e[3].inst == SSP_INST_LIBRARY && s.e[3].len == 4);
	struct packets packets = walk(s.e[3].data, s.e[3].len);
	CHECK(packets.count == 1 && packets.list[0].library == SSP_LIB_MOTION);
	CHECK(ssp_hrm_bpm(s.e[4].data) == 72 && s.e[4].time_ms == 0x04030201);
	CHECK(s.e[5].inst == SSP_INST_TIME_SYNC);
	CHECK(ssp_parse(frame, 0, note, &s) == 0 && s.n == 6);
}

/* The copy lets the sanitizer see a read past the end. */
static void cut_frames(void)
{
	static const unsigned ends[] = { 0, 1, 13, 17, 24, 38, 39 };
	for (unsigned n = 0; n <= sizeof frame; n++) {
		uint8_t copy[sizeof frame + 1];
		uint8_t *p = copy + sizeof copy - (n ? n : 1);
		memcpy(p, frame, n);
		struct seen s = { 0 };
		unsigned whole = 0;
		for (unsigned k = 0; k < sizeof ends / sizeof ends[0]; k++)
			if (n >= ends[k])
				whole = k;
		CHECKF(ssp_parse(p, n, note, &s) == ends[whole] && s.n == whole,
		       "cut at %u: %u events", n, s.n);
	}
}

static void refused(void)
{
	struct seen s = { 0 };
	const uint8_t unknown[] = { SSP_INST_TIME_SYNC, 0x99, SSP_INST_TIME_SYNC };
	CHECK(ssp_parse(unknown, sizeof unknown, note, &s) == 1 && s.n == 1);
	uint8_t sensor[16] = { SSP_INST_BYPASS, 5 };
	CHECK(ssp_parse(sensor, sizeof sensor, note, &s) == 0 && s.n == 1);
	const uint8_t longer[] = { SSP_INST_LIBRARY, 0xff, 0xff, 1, 1, 8, 0 };
	CHECK(ssp_parse(longer, sizeof longer, note, &s) == 0 && s.n == 1);
	CHECK(walk((const uint8_t[]){ 1, 1, 7, 0 }, 4).count == 0);
	CHECK(walk((const uint8_t[]){ 1, 1, 8 }, 3).count == 0);
}

#define PICKUP 1, 1, 8, 1

static bool pickup_at(const struct packets *packets, unsigned i)
{
	return i < packets->count && packets->list[i].library == SSP_LIB_MOTION;
}

static bool steps_at(const struct packets *packets, unsigned i, bool reply, unsigned len)
{
	const struct ssp_packet *packet = &packets->list[i];
	return i < packets->count && packet->library == SSP_LIB_STEPS && packet->reply == reply &&
	       packet->len == len;
}

static void shared_frames(void)
{
	static const uint8_t two[] = { PICKUP, PICKUP };
	struct packets seen = walk(two, sizeof two);
	CHECK(seen.count == 2 && pickup_at(&seen, 0) && pickup_at(&seen, 1));

	static const uint8_t with_short[4 + 3 + 15 + 4 + 15 + 4] = { PICKUP,       1, 1, 3, 0x02,
								     [22] = 1,     3, 3, 1, 0x42,
								     [41] = PICKUP };
	seen = walk(with_short, sizeof with_short);
	CHECK(seen.count == 4 && pickup_at(&seen, 0) && steps_at(&seen, 1, false, 15) &&
	      steps_at(&seen, 2, true, 15) && pickup_at(&seen, 3));

	static const uint8_t with_long[3 + 33 + 4] = { 1, 1, 3, 0x80, [36] = PICKUP };
	seen = walk(with_long, sizeof with_long);
	CHECK(seen.count == 2 && steps_at(&seen, 0, false, 33) && pickup_at(&seen, 1));

	static const uint8_t with_slots[4 + 2 + 3 * 20 + 4] = { 1, 3, 3, 1, 0xc0, 3, [66] = PICKUP };
	seen = walk(with_slots, sizeof with_slots);
	CHECK(seen.count == 2 && steps_at(&seen, 0, true, 62) && pickup_at(&seen, 1));

	static const uint8_t full[3 + 2 + 20 + 4] = { 1, 1, 3, 0xc0, 21, [25] = PICKUP };
	seen = walk(full, sizeof full);
	CHECK(seen.count == 2 && steps_at(&seen, 0, false, 22) && pickup_at(&seen, 1));
}

static void odd_packets(void)
{
	static const uint8_t unknown_first[] = { 1, 1, 12, 9, 1, 1, 8, 4, 5, PICKUP };
	struct packets seen = walk(unknown_first, sizeof unknown_first);
	CHECK(seen.count == 1 && pickup_at(&seen, 0) && seen.list[0].data[0] == 1);

	static const uint8_t longer_report[3 + 16 + 4] = { 1, 1, 3, 2, [18] = 9, PICKUP };
	seen = walk(longer_report, sizeof longer_report);
	CHECK(seen.count == 1 && pickup_at(&seen, 0));

	static const uint8_t cut_slots[4 + 2 + 45] = { 1, 3, 3, 1, 0xc0, 3 };
	CHECK(walk(cut_slots, sizeof cut_slots).count == 0);
	static const uint8_t no_slots[] = { 1, 1, 3, 0xc0, 0 };
	CHECK(walk(no_slots, sizeof no_slots).count == 0);
	static const uint8_t other_reply[4 + 15] = { 1, 3, 3, 2 };
	CHECK(walk(other_reply, sizeof other_reply).count == 0);

	/* A report cut off anywhere is not taken, and what came before it is. */
	static const uint8_t report[4 + 3 + 33] = { PICKUP, 1, 1, 3, 0x80 };
	for (unsigned len = 0; len <= sizeof report; len++) {
		seen = walk(report, len);
		CHECKF(seen.count == (len >= 4) + (len == sizeof report), "cut at %u: %u", len,
		       seen.count);
	}
}

static void random_packets(void)
{
	static const uint8_t common[] = { 1, 1, 1, 3, 3, 8, 0x80, 0xc0, 0, 2 };
	uint32_t seed = 1;
	for (unsigned round = 0; round < 20000; round++) {
		uint8_t data[128];
		unsigned len = round % (sizeof data + 1);
		for (unsigned i = 0; i < len; i++) {
			seed = seed * 1103515245 + 12345;
			data[i] = seed >> 30 ? common[(seed >> 16) % sizeof common] :
					       (uint8_t)(seed >> 16);
		}
		walk(data, len);
	}
}

static void scaling(void)
{
	int16_t v[3];
	ssp_accel_mg((const uint8_t[]){ 0xff, 0x7f, 0x00, 0x80, 0xff, 0xff }, v);
	CHECK(v[0] == 7999 && v[1] == -8000 && v[2] == 0);
	const uint8_t file[12] = { 0x2c, 1, 0xd4, 0xfe, 5, 0, 9, 9, 9, 9, 9, 9 };
	CHECK(ssp_cal_parse(file, 12, v) && v[0] == 300 && v[1] == -300 && v[2] == 5);
	CHECK(!ssp_cal_parse(file, 5, v));
}

int main(void)
{
	messages();
	frames();
	cut_frames();
	refused();
	shared_frames();
	odd_packets();
	random_packets();
	scaling();
	if (failures)
		printf("ssp_test: %d failures\n", failures);
	return failures != 0;
}
