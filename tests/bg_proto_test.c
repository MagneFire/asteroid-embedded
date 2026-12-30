/* The BG hub's frames: what goes over the FIFOs, taken apart in any
 * pieces, and what a broken one does. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "sensors/bg_proto.h"
#include "check.h"

static void test_encode(void)
{
	uint32_t words[BG_FRAME_WORDS_MAX];
	const struct bg_crown_delta delta = { -5 };
	CHECK(bg_frame_encode(words, (struct bg_header){ BG_CROWN_DELTA, 7, 4 }, &delta) == 2);
	CHECK(words[0] == 0x00040782 && words[1] == 0xfffffffb);
	CHECK(bg_frame_encode(words, (struct bg_header){ BG_PING, 1, 0 }, NULL) == 1);
	CHECK(words[0] == 0x00000101);
	/* The padding is zeros whatever was there. */
	memset(words, 0xff, sizeof words);
	CHECK(bg_frame_encode(words, (struct bg_header){ BG_LOG, 0, 5 }, "hello") == 3);
	CHECK(words[2] == 'o');

	uint8_t payload[BG_PAYLOAD_MAX + 1] = { 0 };
	CHECK(bg_frame_encode(words, (struct bg_header){ BG_LOG, 0, BG_PAYLOAD_MAX }, payload) ==
	      BG_FRAME_WORDS_MAX);
	CHECK(bg_frame_encode(words, (struct bg_header){ BG_LOG, 0, BG_PAYLOAD_MAX + 1 },
			      payload) == -EINVAL);
	CHECK(bg_frame_encode(words, (struct bg_header){ 0, 0, 0 }, NULL) == -EINVAL);
}

static void test_every_length(void)
{
	struct bg_decoder decoder;
	uint8_t payload[BG_PAYLOAD_MAX];
	for (unsigned i = 0; i < sizeof payload; i++)
		payload[i] = (uint8_t)(i + 1);
	bg_decoder_init(&decoder);
	for (unsigned length = 0; length <= BG_PAYLOAD_MAX; length++) {
		uint32_t words[BG_FRAME_WORDS_MAX];
		int count = bg_frame_encode(
			words, (struct bg_header){ BG_LOG, (uint8_t)length, (uint16_t)length },
			payload);
		CHECK(count == 1 + (int)(length + 3) / 4);
		for (int i = 0; i < count; i++)
			CHECKF(bg_decoder_feed(&decoder, words[i]) == (i == count - 1),
			       "length %u word %d", length, i);
		CHECK(decoder.frame.header.length == length &&
		      decoder.frame.header.seq == (uint8_t)length &&
		      !memcmp(decoder.frame.payload.bytes, payload, length));
	}
	CHECK(!decoder.dropped);
}

static void test_broken(void)
{
	struct bg_decoder decoder;
	uint32_t words[BG_FRAME_WORDS_MAX];
	bg_decoder_init(&decoder);
	CHECK(!bg_decoder_feed(&decoder, 0) && !bg_decoder_feed(&decoder, UINT32_MAX));
	CHECK(!bg_decoder_feed(&decoder, 0x00000009) && !bg_decoder_feed(&decoder, 0x00000080));
	/* Known, but longer than any frame. */
	CHECK(!bg_decoder_feed(&decoder, (BG_PAYLOAD_MAX + 1) << 16 | BG_LOG));
	CHECK(decoder.dropped == 5);
	/* The next whole frame is taken. */
	const struct bg_light light = { 123 };
	int count = bg_frame_encode(words, (struct bg_header){ BG_LIGHT, 0, 4 }, &light);
	CHECK(count == 2 && !bg_decoder_feed(&decoder, words[0]) &&
	      bg_decoder_feed(&decoder, words[1]));
}

static void test_read(void)
{
	struct bg_frame frame = { .header = { BG_STEPS, 0, 4 } };
	struct bg_steps steps;
	memset(&steps, 0xff, sizeof steps);
	memset(&frame.payload, 0xee, sizeof frame.payload);
	bg_frame_read(&frame, &steps, sizeof steps);
	CHECK(steps.steps == 0xeeeeeeee && !steps.walking);
	frame.header.length = BG_PAYLOAD_MAX;
	uint8_t bytes[2] = { 0 };
	bg_frame_read(&frame, bytes, 1);
	CHECK(bytes[0] == 0xee && !bytes[1]);
}

int main(void)
{
	test_encode();
	test_every_length();
	test_broken();
	test_read();
	printf("bg_proto_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
