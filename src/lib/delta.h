/* Makes a new version of a file from the old one and a list of records, with
 * little-endian numbers:
 *
 *   add_len32 copy_len32 seek32    add_len bytes    copy_len bytes
 *
 * The first bytes are added to those at the position in the old file, the
 * others are copied. The position moves by add_len and the signed seek. */
#ifndef DELTA_H
#define DELTA_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DELTA_RECORD_SIZE 12

struct delta_bytes {
	const uint8_t *data;
	size_t len;
};

/* Returns false unless the whole delta makes exactly out_len bytes. */
__attribute__((warn_unused_result)) bool delta_apply(const struct delta_bytes *old,
						     const struct delta_bytes *delta, uint8_t *out,
						     size_t out_len);
#endif
