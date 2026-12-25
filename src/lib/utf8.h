#ifndef UTF8_H
#define UTF8_H
#include <stdint.h>

/* The first len bytes of text without a character the cut at len split. */
unsigned utf8_cut(const char *text, unsigned len);
/* The first len bytes of data, up to a NUL, into out as a string of at most
 * size - 1 bytes, not cutting a character; its length. */
unsigned utf8_copy(char *out, unsigned size, const uint8_t *data, unsigned len);
/* The codepoint encoded in out (4 bytes at most); its length. */
unsigned utf8_put(char *out, uint32_t codepoint);
#endif
