#include <string.h>
#include "bytes.h"
#include "delta.h"

bool delta_apply(const struct delta_bytes *old, const struct delta_bytes *delta, uint8_t *out,
		 size_t out_len)
{
	const uint8_t *next = delta->data;
	size_t left = delta->len, room = out_len, position = 0;
	while (left) {
		if (left < DELTA_RECORD_SIZE)
			return false;
		uint32_t add_len = le32(next), copy_len = le32(next + 4), seek = le32(next + 8);
		next += DELTA_RECORD_SIZE;
		left -= DELTA_RECORD_SIZE;
		if (add_len > left || copy_len > left - add_len || add_len > room ||
		    copy_len > room - add_len || add_len > old->len - position)
			return false;
		for (uint32_t i = 0; i < add_len; i++)
			out[i] = (uint8_t)(old->data[position + i] + next[i]);
		memcpy(out + add_len, next + add_len, copy_len);
		position += add_len;
		next += add_len + copy_len;
		out += add_len + copy_len;
		left -= add_len + copy_len;
		room -= add_len + copy_len;
		if (seek & 0x80000000) {
			uint32_t back = 0 - seek;
			if (back > position)
				return false;
			position -= back;
		} else if (seek > old->len - position) {
			return false;
		} else {
			position += seek;
		}
	}
	return !room;
}
