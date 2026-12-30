/* Plain and deflated deltas. The first bytes are the sizes of the files. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "lib/delta.h"
#include "lib/inflate.h"

#define HEADER_SIZE   4
#define UNPACKED_SIZE 65536

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	if (size < HEADER_SIZE)
		return 0;
	size_t old_len = (size_t)(data[0] | (data[1] & 3) << 8);
	size_t out_len = (size_t)(data[2] | (data[3] & 3) << 8), used;
	struct delta_bytes old, delta = { NULL, size - HEADER_SIZE };
	uint8_t *old_data = malloc(old_len + 1), *out = malloc(out_len + 1);
	uint8_t *unpacked = malloc(UNPACKED_SIZE), *packed = malloc(delta.len + 1);
	if (!old_data || !out || !unpacked || !packed)
		abort();
	/* One byte more, as malloc(0) may return NULL. */
	for (size_t i = 0; i < old_len; i++)
		old_data[i + 1] = (uint8_t)i;
	old = (struct delta_bytes){ old_data + 1, old_len };
	memcpy(packed + 1, data + HEADER_SIZE, delta.len);
	if (data[1] & 0x80) {
		int ret = deflate_decode(packed + 1, delta.len, unpacked, UNPACKED_SIZE, &delta.len,
					 &used);
		if (ret)
			delta.len = 0;
		delta.data = unpacked;
	} else {
		delta.data = packed + 1;
	}
	if (delta_apply(&old, &delta, out + 1, out_len) && delta.len < out_len)
		abort();
	free(old_data);
	free(out);
	free(unpacked);
	free(packed);
	return 0;
}
