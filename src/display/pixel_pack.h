#ifndef PIXEL_PACK_H
#define PIXEL_PACK_H
#include <stdbool.h>
#include <stdint.h>

/* RGB565 packed as 8 bits of grey a pixel. False if a pixel has a
 * colour, with some of out written. count is even, as for the others. */
bool pack_grey(uint8_t *out, const uint16_t *pixels, uint32_t count);
/* RGB565 with the high byte first. */
void pack_rgb565(uint8_t *out, const uint16_t *pixels, uint32_t count);
/* What pack_grey made as pack_rgb565 would have. out can be greys. */
void pack_grey_as_rgb565(uint8_t *out, const uint8_t *greys, uint32_t count);
#endif
