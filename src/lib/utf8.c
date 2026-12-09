#include <string.h>
#include "lib/utf8.h"

unsigned utf8_cut(const char *s, unsigned n)
{
	unsigned start = n;
	while (start && ((unsigned char)s[start - 1] & 0xc0) == 0x80)
		start--;
	if (!start || !((unsigned char)s[start - 1] & 0x80))
		return n;
	unsigned char lead = (unsigned char)s[start - 1];
	unsigned need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : 2;
	return n - (start - 1) == need ? n : start - 1;
}

unsigned utf8_copy(char *out, unsigned size, const uint8_t *p, unsigned n)
{
	if (!size)
		return 0;
	unsigned k = 0;
	while (k < n && k < size - 1 && p[k])
		k++;
	memcpy(out, p, k);
	if (k < n && p[k])
		k = utf8_cut(out, k);
	out[k] = 0;
	return k;
}

unsigned utf8_put(char *out, uint32_t cp)
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xc0 | cp >> 6);
		out[1] = (char)(0x80 | (cp & 0x3f));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xe0 | cp >> 12);
		out[1] = (char)(0x80 | (cp >> 6 & 0x3f));
		out[2] = (char)(0x80 | (cp & 0x3f));
		return 3;
	}
	out[0] = (char)(0xf0 | cp >> 18);
	out[1] = (char)(0x80 | (cp >> 12 & 0x3f));
	out[2] = (char)(0x80 | (cp >> 6 & 0x3f));
	out[3] = (char)(0x80 | (cp & 0x3f));
	return 4;
}
