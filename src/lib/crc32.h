/* The CRC-32 of zlib and GPT. The first call has a crc of 0, and each
 * call after it the result of the one before. */
#ifndef CRC32_H
#define CRC32_H
#include <stdint.h>

uint32_t crc32(uint32_t crc, const void *buf, uint32_t len);
/* The CRC-32 that sensor hubs use: most significant bit first over
 * little-endian words, the last one padded with zeros, without a final
 * xor. */
uint32_t crc32_words(const uint8_t *data, uint32_t len);
#endif
