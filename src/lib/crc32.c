/* CRC-32 as zlib and the GPT have it, a bit at a time. */
#include <stdint.h>
#include "crc32.h"
#include "bytes.h"

uint32_t crc32(uint32_t crc, const void *buf, uint32_t n)
{
	const uint8_t *p = buf;
	crc = ~crc;
	while (n--) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++)
			crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1));
	}
	return ~crc;
}

static uint32_t crc_word(uint32_t crc, uint32_t word)
{
	static const uint32_t table[16] = { 0x00000000, 0x04c11db7, 0x09823b6e, 0x0d4326d9,
					    0x130476dc, 0x17c56b6b, 0x1a864db2, 0x1e475005,
					    0x2608edb8, 0x22c9f00f, 0x2f8ad6d6, 0x2b4bcb61,
					    0x350c9b64, 0x31cd86d3, 0x3c8ea00a, 0x384fbdbd };
	crc ^= word;
	for (int i = 0; i < 8; i++)
		crc = (crc << 4) ^ table[crc >> 28];
	return crc;
}

uint32_t crc32_words(const uint8_t *data, uint32_t len)
{
	uint32_t crc = 0xffffffffu, i = 0;
	for (; i + 4 <= len; i += 4)
		crc = crc_word(crc, le32(data + i));
	if (i < len) {
		uint32_t word = 0;
		for (unsigned k = 0; i + k < len; k++)
			word |= (uint32_t)data[i + k] << (8 * k);
		crc = crc_word(crc, word);
	}
	return crc;
}
