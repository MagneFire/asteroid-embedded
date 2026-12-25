/* The AP's side of beluga's link to its Apollo3: what the AP writes is
 * read back by the MCU's decoders, and what the MCU sends by the AP's,
 * with the sensor HAL's own command bytes as the reference. */
#include <stdio.h>
#include <string.h>
#include "companion/wire.h"
#include "companion/proto.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

/* The AP's frame in write parts, taken in by the MCU's receiver. */
static void write_roundtrip(unsigned len)
{
	uint8_t frame[WIRE_FRAME_MAX], part[WIRE_WRITE_PART];
	for (unsigned i = 0; i < len; i++)
		frame[WIRE_HEADER + i] = (uint8_t)(i * 7 + 1);
	wire_header_put(frame, 9, WIRE_FLAG_RESYNC, frame + WIRE_HEADER, len);
	unsigned parts = wire_write_parts(len);
	struct wire_rx rx;
	wire_rx_start(&rx);
	enum wire_error err = WIRE_BAD_SUM;
	for (unsigned i = 0; i < parts; i++) {
		wire_write_part(frame, WIRE_HEADER + len, i, part);
		CHECK(wire_rx_part(&rx, part, &err) ==
		      (i + 1 < parts ? WIRE_RX_MORE : WIRE_RX_DONE));
	}
	CHECK(err == WIRE_OK && rx.header.len == len && rx.header.seq == 9 &&
	      rx.header.flags == WIRE_FLAG_RESYNC);
	CHECK(!memcmp(rx.buf + WIRE_HEADER, frame + WIRE_HEADER, len));
}

/* What a 256-byte read returns once the MCU staged part n: its direct
 * area, the registers between, then the FIFO from byte 126. */
static void staged_read(const uint8_t *frame, unsigned total, unsigned n, uint8_t *read)
{
	unsigned off, direct, fifo;
	wire_read_slice(total, n, &off, &direct, &fifo);
	memset(read, 0xee, WIRE_READ_SPAN);
	memcpy(read, frame + off, direct);
	memcpy(read + WIRE_READ_FIFO_AT, frame + off + direct, fifo);
}

static void read_roundtrip(unsigned len)
{
	uint8_t frame[WIRE_FRAME_MAX], read[WIRE_READ_SPAN];
	for (unsigned i = 0; i < len; i++)
		frame[WIRE_HEADER + i] = (uint8_t)(i * 13 + 5);
	wire_header_put(frame, 0x1234, 0, frame + WIRE_HEADER, len);
	unsigned parts = wire_read_parts(len);
	struct wire_rx rx;
	wire_rx_start(&rx);
	enum wire_error err = WIRE_BAD_SUM;
	for (unsigned i = 0; i < parts; i++) {
		staged_read(frame, WIRE_HEADER + len, i, read);
		CHECK(wire_read_part(&rx, read, &err) ==
		      (i + 1 < parts ? WIRE_RX_MORE : WIRE_RX_DONE));
	}
	CHECK(err == WIRE_OK && rx.header.len == len && rx.header.seq == 0x1234);
	CHECK(!memcmp(rx.buf + WIRE_HEADER, frame + WIRE_HEADER, len));
}

static void wire_tests(void)
{
	static const unsigned lens[] = { 0, 1, 25, 112, 113, 240, 241, 400, WIRE_PAYLOAD_MAX };
	for (unsigned i = 0; i < sizeof lens / sizeof lens[0]; i++) {
		write_roundtrip(lens[i]);
		read_roundtrip(lens[i]);
	}

	/* A write part past the frame's end is zeros. */
	uint8_t frame[WIRE_HEADER + 4] = { 0 }, part[WIRE_WRITE_PART];
	memset(part, 0xaa, sizeof part);
	wire_header_put(frame, 1, 0, frame + WIRE_HEADER, 4);
	wire_write_part(frame, sizeof frame, 0, part);
	CHECK(!memcmp(part, frame, sizeof frame) && part[sizeof frame] == 0 &&
	      part[WIRE_WRITE_PART - 1] == 0);

	/* Nothing staged reads as zeros or 0xff: a bad header either way. */
	uint8_t read[WIRE_READ_SPAN];
	struct wire_rx rx;
	enum wire_error err = WIRE_OK;
	memset(read, 0, sizeof read);
	wire_rx_start(&rx);
	CHECK(wire_read_part(&rx, read, &err) == WIRE_RX_BAD && err == WIRE_BAD_HEADER);
	memset(read, 0xff, sizeof read);
	wire_rx_start(&rx);
	CHECK(wire_read_part(&rx, read, &err) == WIRE_RX_BAD && err == WIRE_BAD_HEADER);

	/* A length over the most a packet carries. */
	uint8_t big[WIRE_HEADER] = { 0 };
	wire_header_put(big, 0, 0, NULL, 0);
	big[6] = (uint8_t)(WIRE_PAYLOAD_MAX + 1);
	big[7] = (uint8_t)((WIRE_PAYLOAD_MAX + 1) >> 8);
	big[3] = 0;
	unsigned sum = 0;
	for (unsigned i = 0; i < WIRE_HEADER; i++)
		sum += big[i];
	big[3] = (uint8_t)(0xff - (sum & 0xff));
	memset(read, 0, sizeof read);
	memcpy(read, big, sizeof big);
	wire_rx_start(&rx);
	CHECK(wire_read_part(&rx, read, &err) == WIRE_RX_BAD && err == WIRE_TOO_LONG);

	/* A payload byte changed on the way. */
	uint8_t f[WIRE_HEADER + 30];
	for (unsigned i = 0; i < 30; i++)
		f[WIRE_HEADER + i] = (uint8_t)i;
	wire_header_put(f, 2, 0, f + WIRE_HEADER, 30);
	staged_read(f, sizeof f, 0, read);
	read[WIRE_HEADER + 3] ^= 0x10;
	wire_rx_start(&rx);
	CHECK(wire_read_part(&rx, read, &err) == WIRE_RX_BAD && err == WIRE_BAD_SUM);
}

static void mode_tests(void)
{
	uint8_t out[64];
	unsigned mode;
	struct proto_time t = { 1764763200, -150 }, got;
	for (unsigned m = PROTO_MODE_NORMAL; m <= PROTO_MODE_POWER_OFF; m++) {
		int n = proto_work_mode_put(out, sizeof out, m, &t);
		CHECK(n > 0 && proto_work_mode(out, (unsigned)n, &mode, &got) && mode == m &&
		      got.time == t.time && got.zone_min == t.zone_min);
	}
	/* As AsteroidOS's service writes it: mode 0 left out, the time and
	 * the zone in field 2. */
	struct proto_time t0 = { 1000, 60 };
	static const uint8_t normal[] = { 0x12, 0x05, 0x08, 0xe8, 0x07, 0x18, 0x78 };
	int n = proto_work_mode_put(out, sizeof out, PROTO_MODE_NORMAL, &t0);
	CHECK(n == (int)sizeof normal && !memcmp(out, normal, sizeof normal));
	CHECK(proto_work_mode_put(out, 4, PROTO_MODE_NORMAL, &t0) == -1);
	/* With no time the time message is there, empty. */
	struct proto_time none = { 0, 0 };
	n = proto_work_mode_put(out, sizeof out, PROTO_MODE_WRISTBAND, &none);
	CHECK(n == 4 && out[0] == 0x08 && out[1] == 1 && out[2] == 0x12 && out[3] == 0);

	n = proto_battery_put(out, sizeof out, 57);
	CHECK(n > 0 && proto_battery(out, (unsigned)n) == 57);
	n = proto_battery_put(out, sizeof out, 250);
	CHECK(n > 0 && proto_battery(out, (unsigned)n) == 100);

	n = proto_boot_put(out, sizeof out, &t);
	CHECK(n > 0 && proto_boot(out, (unsigned)n, &got) && got.time == t.time &&
	      got.zone_min == t.zone_min);
	static const uint8_t boot_head[] = { 0x08, 0x02, 0x12, 0x02, 0x08, 0x01, 0x1a };
	CHECK(!memcmp(out, boot_head, sizeof boot_head));
	n = proto_oobe_put(out, sizeof out);
	CHECK(n == 2 && out[0] == 0x08 && out[1] == 0x01);

	/* The MCU's reply read back, and one with an unknown field. */
	struct proto_reply r = { PROTO_MODE_NORMAL,
				 PROTO_MODE_WRISTBAND,
				 PROTO_REBOOT_PIN,
				 { 1764763200, 330 } },
			   back;
	n = proto_reply_put(out, sizeof out, &r);
	CHECK(n > 0 && proto_reply_get(out, (unsigned)n, &back) && back.mode == r.mode &&
	      back.last_mode == r.last_mode && back.reboot == r.reboot &&
	      back.time.time == r.time.time && back.time.zone_min == r.time.zone_min);
	CHECK(back.ae_proto == 0 && n > 2 && out[n - 2] != 0x78);
	static const uint8_t extra[] = { 0x08, 0x01, 0x10, 0x07, 0x28, 0x03 };
	CHECK(proto_reply_get(extra, sizeof extra, &back) && back.mode == 1 &&
	      back.reboot == PROTO_REBOOT_OTHER && !back.time.time && !back.ae_proto);
	/* This firmware's MCU says so in field 15, last. */
	r.ae_proto = PROTO_AE_VERSION;
	n = proto_reply_put(out, sizeof out, &r);
	CHECK(n > 2 && out[n - 2] == 0x78 && out[n - 1] == PROTO_AE_VERSION &&
	      proto_reply_get(out, (unsigned)n, &back) && back.ae_proto == PROTO_AE_VERSION &&
	      back.mode == r.mode && back.reboot == r.reboot);
	CHECK(proto_reply_get(out, 0, &back) && !back.mode && !back.reboot);
	static const uint8_t cut[] = { 0x22, 0x05, 0x10, 0x01 };
	CHECK(!proto_reply_get(cut, sizeof cut, &back));
	static const uint8_t bad_type[] = { 0x0b };
	CHECK(!proto_reply_get(bad_type, sizeof bad_type, &back));
}

static void command_tests(void)
{
	/* The HAL's command templates, as the MCU's own test has them. */
	static const uint8_t enable[] = { 0x08, 0x03, 0x2a, 0x10, 0x0d, 0x01, 0x00,
					  0x00, 0x00, 0x10, 0x01, 0x19, 0x00, 0x11,
					  0x22, 0x33, 0x44, 0x55, 0x66, 0x00 };
	static const uint8_t disable[] = { 0x08, 0x03, 0x2a, 0x10, 0x0d, 0x13, 0x00,
					   0x00, 0x00, 0x10, 0x00, 0x19, 0x01, 0x00,
					   0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	static const uint8_t batch[] = { 0x08, 0x07, 0x22, 0x17, 0x0d, 0x1a, 0x00, 0x00, 0x00,
					 0x11, 0x00, 0x2d, 0x31, 0x01, 0x00, 0x00, 0x00, 0x00,
					 0x19, 0x00, 0xca, 0x9a, 0x3b, 0x00, 0x00, 0x00, 0x00 };
	static const uint8_t flush[] = { 0x08, 0x02, 0x1a, 0x05, 0x0d, 0x24, 0x00, 0x01, 0x00 };
	uint8_t out[64];
	struct proto_sns_cmd c = { .op = PROTO_SNS_ACTIVATE,
				   .handle = PROTO_SNS_ACCEL,
				   .enable = true,
				   .time_ns = 0x0066554433221100ull },
			     back;
	int n = proto_sns_cmd_put(out, sizeof out, &c);
	CHECK(n == (int)sizeof enable && !memcmp(out, enable, sizeof enable));
	c = (struct proto_sns_cmd){ .op = PROTO_SNS_ACTIVATE,
				    .handle = PROTO_SNS_STEP_COUNTER,
				    .time_ns = 1 };
	n = proto_sns_cmd_put(out, sizeof out, &c);
	CHECK(n == (int)sizeof disable && !memcmp(out, disable, sizeof disable));
	c = (struct proto_sns_cmd){ .op = PROTO_SNS_BATCH,
				    .handle = PROTO_SNS_WRIST_TILT,
				    .period_ns = 20000000,
				    .latency_ns = 1000000000 };
	n = proto_sns_cmd_put(out, sizeof out, &c);
	CHECK(n == (int)sizeof batch && !memcmp(out, batch, sizeof batch));
	CHECK(proto_sns_cmd(out, (unsigned)n, &back) && back.op == PROTO_SNS_BATCH &&
	      back.handle == PROTO_SNS_WRIST_TILT && back.period_ns == 20000000 &&
	      back.latency_ns == 1000000000);
	c = (struct proto_sns_cmd){ .op = PROTO_SNS_FLUSH, .handle = 65572 };
	n = proto_sns_cmd_put(out, sizeof out, &c);
	CHECK(n == (int)sizeof flush && !memcmp(out, flush, sizeof flush));
	c.op = 5;
	CHECK(proto_sns_cmd_put(out, sizeof out, &c) == -1);
	c.op = PROTO_SNS_FLUSH;
	CHECK(proto_sns_cmd_put(out, 4, &c) == -1);
}

static void report_tests(void)
{
	struct proto_sns_event e[5] = {
		{ PROTO_SNS_ACCEL,
		  0x0102030405060708ull,
		  { proto_float_bits(0.5f), proto_float_bits(-9.80665f), proto_float_bits(1.25f),
		    PROTO_SNS_HIGH } },
		{ PROTO_SNS_STEP_COUNTER, 5000000000ull, { proto_float_bits(1234.0f), 0, 0, 0 } },
		{ PROTO_SNS_HEART_RATE, 9, { proto_float_bits(72.0f), PROTO_SNS_HIGH, 0, 0 } },
		{ PROTO_SNS_HEART_RATE, 10, { 0, (uint32_t)PROTO_SNS_NO_CONTACT, 0, 0 } },
		{ PROTO_SNS_META, 7, { PROTO_SNS_ACCEL, 0, 0, 0 } },
	};
	uint8_t out[PROTO_SNS_REPORT_MAX];
	unsigned n = proto_sns_report(out, sizeof out, e, 5);
	CHECK(n > 0);
	struct proto_sns_event got[PROTO_SNS_EVENTS];
	CHECK(proto_sns_report_get(out, n, got, PROTO_SNS_EVENTS) == 5);
	for (unsigned i = 0; i < 5; i++)
		CHECK(got[i].handle == e[i].handle && got[i].time_ns == e[i].time_ns &&
		      !memcmp(got[i].word, e[i].word, sizeof e[i].word));
	/* More events than room: the first ones. */
	CHECK(proto_sns_report_get(out, n, got, 2) == 2 && got[1].handle == PROTO_SNS_STEP_COUNTER);
	/* Only field 1, and nothing at all. */
	CHECK(proto_sns_report_get(out, 2, got, PROTO_SNS_EVENTS) == 0);
	CHECK(proto_sns_report_get(out, 0, got, PROTO_SNS_EVENTS) == 0);
	/* Cut short inside an event. */
	CHECK(proto_sns_report_get(out, n - 3, got, PROTO_SNS_EVENTS) == -1);

	/* A scalar in SensorsRawData's field 2, as a firmware may send a
	 * light reading. */
	static const uint8_t scalar[] = { 0x08, 0x01, 0x12, 0x0c, 0x0d, 0x05, 0x00, 0x00,
					  0x00, 0x1a, 0x05, 0x15, 0x00, 0x00, 0x48, 0x43 };
	CHECK(proto_sns_report_get(scalar, sizeof scalar, got, 1) == 1 &&
	      got[0].handle == PROTO_SNS_LIGHT && got[0].word[0] == proto_float_bits(200.0f));
	/* A field of a wire type protobuf does not have. */
	static const uint8_t bad[] = { 0x08, 0x01, 0x12, 0x02, 0x0f, 0x00 };
	CHECK(proto_sns_report_get(bad, sizeof bad, got, 1) == -1);
}

int main(void)
{
	wire_tests();
	mode_tests();
	command_tests();
	report_tests();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
