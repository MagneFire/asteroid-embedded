#include <errno.h>
#include <string.h>
#include "sensors/bg_proto.h"

static bool is_header(struct bg_header header)
{
	bool known = (header.type >= BG_PING && header.type <= BG_LAST_COMMAND) ||
		     (header.type >= BG_VERSION && header.type <= BG_LAST_EVENT);
	return known && header.length <= BG_PAYLOAD_MAX;
}

int bg_frame_encode(uint32_t words[BG_FRAME_WORDS_MAX], struct bg_header header,
		    const void *payload)
{
	if (!is_header(header))
		return -EINVAL;
	unsigned count = 1 + (header.length + 3u) / 4;
	words[count - 1] = 0;
	memcpy(words, &header, sizeof header);
	if (header.length)
		memcpy(words + 1, payload, header.length);
	return (int)count;
}

void bg_decoder_init(struct bg_decoder *decoder)
{
	memset(decoder, 0, sizeof *decoder);
}

bool bg_decoder_feed(struct bg_decoder *decoder, uint32_t word)
{
	if (!decoder->have) {
		struct bg_header header;
		memcpy(&header, &word, sizeof header);
		if (!is_header(header)) {
			decoder->dropped++;
			return false;
		}
		decoder->frame.header = header;
		decoder->want = (header.length + 3u) / 4;
	} else {
		decoder->frame.payload.words[decoder->have - 1] = word;
	}
	if (decoder->have++ < decoder->want)
		return false;
	decoder->have = 0;
	return true;
}

void bg_frame_read(const struct bg_frame *frame, void *payload, unsigned size)
{
	unsigned length = frame->header.length < size ? frame->header.length : size;
	memset(payload, 0, size);
	memcpy(payload, frame->payload.bytes, length);
}
