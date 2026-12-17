/* zlib and raw deflate streams into output buffers of every size from tiny to generous. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "lib/inflate.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	if (!size)
		return 0;
	size_t cap = (size_t)data[0] << (data[0] & 7);
	uint8_t *out = malloc(cap ? cap : 1);
	uint8_t *in = malloc(size);
	if (!out || !in) {
		free(out);
		free(in);
		return 0;
	}
	memcpy(in, data + 1, size - 1);
	size_t n, used;
	zlib_inflate(in, size - 1, out, cap, &n);
	deflate_decode(in, size - 1, out, cap, &n, &used);
	adler32(1, in, size - 1);
	free(out);
	free(in);
	return 0;
}
