/* The Huawei Watch 2 sensor hub framing: requests built byte for byte,
 * frames from the hub checked and put back together, replies read. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "sensors/xpro_proto.h"
#include "check.h"

static unsigned hex(const char *s, uint8_t *out)
{
	unsigned n = 0;
	for (; *s; s++) {
		if (*s == ' ')
			continue;
		unsigned v;
		sscanf(s, "%2x", &v);
		out[n++] = (uint8_t)v;
		s++;
	}
	return n;
}

/* The frame is the bytes given, then zeros to XPRO_FRAME. */
static void request(const char *name, uint8_t svc, uint8_t cmd, const uint8_t *payload,
		    unsigned len, const char *bytes)
{
	uint8_t want[XPRO_FRAME] = { 0 }, got[XPRO_FRAME];
	hex(bytes, want);
	if (xpro_encode(got, svc, cmd, payload, len) != XPRO_FRAME ||
	    memcmp(got, want, XPRO_FRAME)) {
		printf("%s: encode differs\n", name);
		failures++;
	}
}

/* A frame from the hub with a right CRC: control, sequence number,
 * service and command, then data. */
static void hub_frame(uint8_t *f, uint8_t ctrl, uint8_t fsn, uint8_t svc, uint8_t cmd,
		      const uint8_t *data, unsigned n)
{
	uint8_t *b = f + XPRO_HEADER;
	unsigned k = 0;
	memset(f, 0, XPRO_FRAME);
	f[0] = XPRO_TO_AP;
	f[1] = XPRO_SOF;
	b[k++] = ctrl;
	if (ctrl != XPRO_SINGLE)
		b[k++] = fsn;
	if (ctrl == XPRO_SINGLE || ctrl == XPRO_FIRST) {
		b[k++] = svc;
		b[k++] = cmd;
	}
	memcpy(b + k, data, n);
	k += n;
	f[2] = (uint8_t)(k >> 8);
	f[3] = (uint8_t)k;
	uint16_t c = xpro_crc16(f + 1, k + 3);
	b[k] = (uint8_t)(c >> 8);
	b[k + 1] = (uint8_t)c;
}

static void test_requests(void)
{
	uint8_t pl[300];
	unsigned n;

	n = xpro_version_request(pl);
	request("version", XPRO_SVC_DEVICE, XPRO_DEV_VERSION, pl, n,
		"21 5a 00 05 00 01 07 07 00 73 aa");

	n = xpro_time_request(pl, 1700000000, 0);
	request("time", XPRO_SVC_DEVICE, XPRO_DEV_SET_TIME, pl, n,
		"21 5a 00 0d 00 01 05 01 04 65 53 f1 00 02 02 00 00 4a b7");

	n = xpro_activate_request(pl, XPRO_HEART_RATE, 0);
	request("activate", XPRO_SVC_SENSOR, XPRO_SNS_ACTIVATE, pl, n,
		"21 5a 00 0e 00 15 01 81 09 02 01 40 03 01 00 04 01 00 c7 05");

	n = xpro_sensor_request(pl, XPRO_HEART_RATE);
	request("deactivate", XPRO_SVC_SENSOR, XPRO_SNS_DEACTIVATE, pl, n,
		"21 5a 00 0b 00 15 02 81 06 02 01 40 03 01 00 40 cc");

	n = xpro_batch_request(pl, XPRO_HEART_RATE, 200, 0);
	request("batch", XPRO_SVC_SENSOR, XPRO_SNS_BATCH, pl, n,
		"21 5a 00 17 00 15 04 81 12 02 01 40 03 01 00 04 04 00 00 00 c8 05 04 00 00 00 00 00 88");

	n = xpro_sensor_request(pl, XPRO_STEP_COUNTER);
	request("flush", XPRO_SVC_SENSOR, XPRO_SNS_FLUSH, pl, n,
		"21 5a 00 0b 00 15 05 81 06 02 01 42 03 01 00 1c 0f");

	const uint8_t als[8] = { 0xfa, 0, 0, 0, 1 };
	n = xpro_parameter_request(pl, XPRO_LIGHT, als, sizeof als);
	request("parameter", XPRO_SVC_SENSOR, XPRO_SNS_PARAMETER, pl, n,
		"21 5a 00 15 00 15 06 81 10 02 01 05 03 01 00 04 08 fa 00 00 00 01 00 00 00 0f d3");

	n = xpro_ulpm_request(pl, 1, 8, 390, 390, 2999, 3154);
	request("ulpm", XPRO_SVC_SENSOR, XPRO_SNS_SET_ULPM, pl, n,
		"21 5a 00 1b 00 15 0a 81 16 02 01 01 03 01 08 04 02 01 86 05 02 01 86 06 02 0b b7 "
		"07 02 0c 52 d7 a7");

	uint8_t f[XPRO_FRAME];
	CHECK(xpro_encode(f, XPRO_SVC_SENSOR, 1, pl, XPRO_PAYLOAD_MAX) == XPRO_FRAME);
	CHECK(f[2] == 0 && f[3] == XPRO_BODY_MAX);
	CHECK(xpro_encode(f, XPRO_SVC_SENSOR, 1, pl, XPRO_PAYLOAD_MAX + 1) == 0);

	/* A container of 128 bytes or more has a two-byte length. */
	uint8_t big[120] = { 0 };
	n = xpro_parameter_request(pl, XPRO_ACCEL, big, sizeof big);
	CHECK(n == 3 + 6 + 2 + 120 && pl[0] == 0x81 && pl[1] == 0x81 && pl[2] == 0x00);
}

static void test_crc(void)
{
	CHECK(xpro_crc16((const uint8_t *)"123456789", 9) == 0x31c3);
	CHECK(xpro_crc16(NULL, 0) == 0);
}

static void test_lengths(void)
{
	static const unsigned lens[] = { 0, 1, 127, 128, 300, 1062, 16383, 16384, 100000 };
	for (unsigned i = 0; i < sizeof lens / sizeof lens[0]; i++) {
		uint8_t b[4];
		unsigned got = 0;
		unsigned k = xpro_put_len(b, lens[i]);
		CHECK(k == (lens[i] < 128 ? 1u : lens[i] < 16384 ? 2u : 3u));
		CHECK(xpro_get_len(b, k, &got) == (int)k && got == lens[i]);
		CHECK(xpro_get_len(b, k - 1, &got) == -EINVAL);
	}
	const uint8_t four[] = { 0x81, 0x81, 0x81, 0x01 };
	unsigned got;
	CHECK(xpro_get_len(four, 4, &got) == -EINVAL);

	const uint8_t tlvs[] = { 1, 1, 0x44, 3, 0x81, 0x00 };
	const uint8_t *p = tlvs;
	struct xpro_tlv t;
	CHECK(xpro_tlv_next(&p, tlvs + sizeof tlvs, &t) && t.tag == 1 && t.len == 1 &&
	      t.value[0] == 0x44);
	CHECK(!xpro_tlv_next(&p, tlvs + sizeof tlvs, &t));
}

/* The frame the vendor kernel makes up for a wrist tilt raised on its
 * own line: the same bytes as the hub's report of one. */
static void test_tilt_frame(void)
{
	uint8_t f[XPRO_FRAME] = { 0 };
	hex("12 5a 00 0c 00 15 81 01 01 44 02 01 00 03 01 00 ac 00", f);
	struct xpro_frame fr;
	const char *why = NULL;
	CHECK(xpro_decode(f, &fr, &why) == XPRO_OK);
	CHECK(fr.ctrl == XPRO_SINGLE && fr.svc == XPRO_SVC_SENSOR && fr.cmd == XPRO_SNS_REPORT &&
	      fr.len == 9);
	struct xpro_report r;
	CHECK(xpro_report(fr.data, fr.len, &r));
	CHECK(r.sensor == XPRO_WRIST_TILT && r.status == 0 && r.len == 1 && r.data[0] == 0);

	struct xpro_rx rx = { 0 };
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_OK && rx.svc == XPRO_SVC_SENSOR && rx.len == 9);

	f[16] ^= 1;
	CHECK(xpro_decode(f, &fr, &why) == XPRO_BAD && !strcmp(why, "crc"));
	f[16] ^= 1;
	f[0] = XPRO_TO_HUB;
	CHECK(xpro_decode(f, &fr, &why) == XPRO_BAD && !strcmp(why, "header"));
	f[0] = XPRO_TO_AP;
	f[3] = XPRO_BODY_MAX + 1;
	CHECK(xpro_decode(f, &fr, &why) == XPRO_BAD && !strcmp(why, "length"));
}

/* 22 accelerometer samples take 132 bytes: a report over two frames with
 * a two-byte length. */
static void test_multi_frame(void)
{
	uint8_t msg[160], f[XPRO_FRAME];
	unsigned n = 0;
	msg[n++] = 1;
	msg[n++] = 1;
	msg[n++] = XPRO_ACCEL;
	msg[n++] = 2;
	msg[n++] = 1;
	msg[n++] = 3;
	msg[n++] = 3;
	n += xpro_put_len(msg + n, 132);
	for (unsigned i = 0; i < 22; i++) {
		int16_t v[3] = { (int16_t)i, (int16_t)-i, 4096 };
		memcpy(msg + n, v, 6);
		n += 6;
	}
	CHECK(n == 141);

	struct xpro_rx rx = { 0 };
	const char *why;
	hub_frame(f, XPRO_FIRST, 0, XPRO_SVC_SENSOR, XPRO_SNS_REPORT, msg, 118);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_MORE);
	hub_frame(f, XPRO_LAST, 1, 0, 0, msg + 118, n - 118);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_OK);
	CHECK(rx.svc == XPRO_SVC_SENSOR && rx.cmd == XPRO_SNS_REPORT && rx.len == n &&
	      !memcmp(rx.data, msg, n));
	struct xpro_report r;
	CHECK(xpro_report(rx.data, rx.len, &r) && r.sensor == XPRO_ACCEL && r.status == 3 &&
	      r.len == 132);
	int16_t last[3];
	memcpy(last, r.data + 21 * 6, 6);
	CHECK(last[0] == 21 && last[1] == -21 && last[2] == 4096);

	/* Three frames, the middle one with a wrong number, then a middle
	 * one with no first. */
	rx.started = false;
	hub_frame(f, XPRO_FIRST, 0, XPRO_SVC_SENSOR, XPRO_SNS_REPORT, msg, 60);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_MORE);
	hub_frame(f, XPRO_MIDDLE, 1, 0, 0, msg + 60, 60);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_MORE);
	hub_frame(f, XPRO_LAST, 1, 0, 0, msg + 120, n - 120);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_BAD && !strcmp(why, "sequence"));
	hub_frame(f, XPRO_MIDDLE, 0, 0, 0, msg, 10);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_BAD);
	hub_frame(f, XPRO_FIRST, 1, XPRO_SVC_SENSOR, XPRO_SNS_REPORT, msg, 10);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_BAD);

	/* A single frame in the middle of a message starts over. */
	hub_frame(f, XPRO_FIRST, 0, XPRO_SVC_SENSOR, XPRO_SNS_REPORT, msg, 60);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_MORE);
	hub_frame(f, XPRO_SINGLE, 0, XPRO_SVC_DEVICE, XPRO_DEV_VERSION, msg, 4);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_OK && rx.svc == XPRO_SVC_DEVICE && rx.len == 4);

	/* Nine frames of 120 bytes are more than a message holds. */
	uint8_t fill[120] = { 0 };
	hub_frame(f, XPRO_FIRST, 0, XPRO_SVC_SENSOR, XPRO_SNS_REPORT, fill, 118);
	CHECK(xpro_rx_feed(&rx, f, &why) == XPRO_MORE);
	int r9 = XPRO_MORE;
	for (unsigned i = 1; i < XPRO_FRAMES_MAX && r9 == XPRO_MORE; i++) {
		hub_frame(f, XPRO_MIDDLE, (uint8_t)i, 0, 0, fill, 120);
		r9 = xpro_rx_feed(&rx, f, &why);
	}
	CHECK(r9 == XPRO_BAD && !strcmp(why, "too long"));
}

static void test_replies(void)
{
	uint8_t f[XPRO_FRAME] = { 0 };
	hex("12 5a 00 14 00 15 01 81 0f 01 01 40 02 01 00 03 01 00 7f 04 00 01 86 a0 04 6d", f);
	struct xpro_frame fr;
	CHECK(xpro_decode(f, &fr, NULL) == XPRO_OK && fr.cmd == XPRO_SNS_ACTIVATE);
	CHECK(xpro_result(fr.data, fr.len) == XPRO_RESULT_OK);

	const uint8_t plain[] = { 0x7f, 4, 0x00, 0x01, 0x86, 0xa0 };
	CHECK(xpro_result(plain, sizeof plain) == XPRO_RESULT_OK);
	const uint8_t failed[] = { 0x81, 0x09, 2, 1, 0x40, 0x7f, 4, 0x00, 0x01, 0x86, 0xa1 };
	CHECK(xpro_result(failed, sizeof failed) == 100001);
	const uint8_t value_7f[] = { 1, 1, 0x7f, 0x7f, 4, 0, 0, 0, 5 };
	CHECK(xpro_result(value_7f, sizeof value_7f) == 5);
	const uint8_t none[] = { 1, 1, 0x40 };
	CHECK(xpro_result(none, sizeof none) == -1);
	const uint8_t short_result[] = { 0x7f, 2, 0, 1 };
	CHECK(xpro_result(short_result, sizeof short_result) == -1);

	const uint8_t ver[] = { 7, 9, 'S', 'A', 'W', '_', '1', '.', '0', '.', '2' };
	char s[16];
	CHECK(xpro_version(ver, sizeof ver, s, sizeof s) && !strcmp(s, "SAW_1.0.2"));
	char cut[5];
	CHECK(xpro_version(ver, sizeof ver, cut, sizeof cut) && !strcmp(cut, "SAW_"));
	CHECK(!xpro_version(plain, sizeof plain, s, sizeof s));
	const uint8_t over[] = { 7, 9, 'S' };
	CHECK(!xpro_version(over, sizeof over, s, sizeof s));
}

/* Step counter samples are a time and the count, heart rate ones the
 * rate and its status. */
static void test_reports(void)
{
	const uint8_t steps[] = { 1,    1,    XPRO_STEP_COUNTER,
				  2,    1,    0,
				  3,    16,   1,
				  0,    0,    0,
				  0x10, 0x27, 0,
				  0,    2,    0,
				  0,    0,    0x11,
				  0x27, 0,    0 };
	struct xpro_report r;
	CHECK(xpro_report(steps, sizeof steps, &r) && r.sensor == XPRO_STEP_COUNTER && r.len == 16);
	uint32_t count;
	memcpy(&count, r.data + 8 + 4, 4);
	CHECK(count == 10001);

	const uint8_t hr[] = { 1, 1, XPRO_HEART_RATE, 2, 1, 0, 3, 4, 70, 1, 72, 3 };
	CHECK(xpro_report(hr, sizeof hr, &r) && r.sensor == XPRO_HEART_RATE && r.len == 4 &&
	      r.data[2] == 72 && r.data[3] == 3);

	CHECK(!xpro_report(hr, sizeof hr - 1, &r));
	CHECK(!xpro_report(hr, 7, &r));
}

/* The wear sensor's byte is 0 on the body, as the vendor's daemon reads
 * it. */
static void test_wear(void)
{
	const uint8_t on[] = { 1, 1, XPRO_WEAR, 2, 1, 0, 3, 1, 0 };
	const uint8_t off[] = { 1, 1, XPRO_WEAR, 2, 1, 0, 3, 1, 1 };
	const uint8_t empty[] = { 1, 1, XPRO_WEAR, 2, 1, 0, 3, 0 };
	struct xpro_report r;
	CHECK(xpro_report(on, sizeof on, &r) && r.sensor == XPRO_WEAR && xpro_wear(&r) == 1);
	CHECK(xpro_report(off, sizeof off, &r) && xpro_wear(&r) == 0);
	CHECK(xpro_report(empty, sizeof empty, &r) && xpro_wear(&r) == -1);
	CHECK(!xpro_report(off, sizeof off - 1, &r));
}

static void test_flp(void)
{
	const float lat = 52.0907f, lon = 5.1214f, speed = 2.5f, accuracy = 8, altitude = 4.5f,
		    heading = 270;
	const uint32_t time = 1764763200;
	uint8_t rec[XPRO_FLP_RECORD] = { XPRO_FLP_FIX, 1 };
	memcpy(rec + 4, &lat, 4);
	memcpy(rec + 8, &lon, 4);
	memcpy(rec + 12, &speed, 4);
	memcpy(rec + 16, &accuracy, 4);
	memcpy(rec + 20, &time, 4);
	memcpy(rec + 24, &altitude, 4);
	memcpy(rec + 28, &heading, 4);
	struct xpro_fix f;
	CHECK(xpro_flp(rec, &f) == XPRO_FLP_FIX && f.passed);
	CHECK(f.lat == lat && f.lon == lon && f.speed == speed && f.accuracy == accuracy);
	CHECK(f.time == time && f.altitude == altitude && f.heading == heading);
	rec[1] = 0;
	CHECK(xpro_flp(rec, &f) == XPRO_FLP_FIX && !f.passed);

	const uint8_t sats[XPRO_FLP_RECORD] = { XPRO_FLP_SATELLITES, 0, 0, 0, 1, 7 };
	unsigned system;
	CHECK(xpro_flp(sats, &f) == XPRO_FLP_SATELLITES);
	CHECK(xpro_flp_satellites(sats, &system) == 7 && system == 1);
	const uint8_t other[XPRO_FLP_RECORD] = { 2 };
	CHECK(xpro_flp(other, &f) == -EINVAL);
}

static void test_pressure(void)
{
	const uint8_t two[] = { 1,    1,    XPRO_PRESSURE, 2, 1,    0,    3,    8,
				0xcd, 0x8b, 0x01,          0, 0x80, 0x86, 0x01, 0 };
	const uint8_t low[] = { 1, 1, XPRO_PRESSURE, 2, 1, 0, 3, 4, 0x8f, 0x65, 0, 0 };
	const uint8_t high[] = { 1, 1, XPRO_PRESSURE, 2, 1, 0, 3, 4, 0x31, 0xec, 0x01, 0 };
	const uint8_t empty[] = { 1, 1, XPRO_PRESSURE, 2, 1, 0, 3, 0 };
	struct xpro_report r;
	int32_t p = 0;
	CHECK(xpro_report(two, sizeof two, &r) && xpro_pressure(&r, &p) && p == 4150272);
	CHECK(xpro_report(low, sizeof low, &r) && !xpro_pressure(&r, &p));
	CHECK(xpro_report(high, sizeof high, &r) && !xpro_pressure(&r, &p));
	CHECK(xpro_report(empty, sizeof empty, &r) && !xpro_pressure(&r, &p));
	CHECK(p == 4150272);
}

int main(void)
{
	test_crc();
	test_requests();
	test_lengths();
	test_tilt_frame();
	test_multi_frame();
	test_replies();
	test_reports();
	test_wear();
	test_flp();
	test_pressure();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
