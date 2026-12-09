#ifndef UTF8_H
#define UTF8_H
#include <stdint.h>

/* The first n bytes of s without a character the cut at n split. */
unsigned utf8_cut(const char *s, unsigned n);
/* The first n bytes of p, up to a NUL, into out as a string of at most
 * size - 1 bytes, not cutting a character; its length. */
unsigned utf8_copy(char *out, unsigned size, const uint8_t *p, unsigned n);
/* Code point cp encoded in out (4 bytes at most); its length. */
unsigned utf8_put(char *out, uint32_t cp);
#endif
