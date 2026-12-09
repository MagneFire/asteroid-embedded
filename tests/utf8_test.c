/* Host test of the UTF-8 cut and copy: 2, 3 and 4 byte characters
 * across the end of the buffer, and the encoder against known bytes. */
#include <string.h>
#include "lib/utf8.h"
#include "check.h"

/* pad bytes of 'a' then s, copied into a buffer of size bytes. */
static unsigned copy(char *out, unsigned size, unsigned pad, const char *s)
{
	uint8_t in[128];
	memset(in, 'a', pad);
	memcpy(in + pad, s, strlen(s));
	return utf8_copy(out, size, in, pad + (unsigned)strlen(s));
}

int main(void)
{
	static const char *const chars[] = { "\xc3\xa9", "\xe4\xb8\xad", "\xf0\x9f\x98\x80" };
	char out[16];
	for (unsigned c = 0; c < 3; c++) {
		unsigned len = (unsigned)strlen(chars[c]);
		for (unsigned pad = 0; pad + len <= 20; pad++) {
			unsigned n = copy(out, sizeof out, pad, chars[c]);
			unsigned want = pad + len <= 15 ? pad + len : pad < 15 ? pad : 15;
			CHECKF(n == want && out[n] == 0, "char %u pad %u: %u, want %u", c, pad, n,
			       want);
			CHECK(n != pad + len || !memcmp(out + pad, chars[c], len));
		}
	}

	CHECK(utf8_copy(out, sizeof out, (const uint8_t *)"ab\0cd", 5) == 2 && !strcmp(out, "ab"));
	CHECK(utf8_copy(out, 1, (const uint8_t *)"ab", 2) == 0 && !out[0]);
	out[0] = 'x';
	CHECK(utf8_copy(out, 0, (const uint8_t *)"ab", 2) == 0 && out[0] == 'x');
	CHECK(utf8_cut("ab\xe4\xb8", 4) == 2);
	CHECK(utf8_cut("ab\xe4\xb8\xad", 5) == 5);
	CHECK(utf8_cut("\x80\x80", 2) == 2);
	CHECK(utf8_cut("a\x80", 2) == 2);

	static const struct {
		uint32_t cp;
		const char *s;
	} enc[] = { { 0x41, "A" },
		    { 0xe9, "\xc3\xa9" },
		    { 0x7ff, "\xdf\xbf" },
		    { 0x4e2d, "\xe4\xb8\xad" },
		    { 0xffff, "\xef\xbf\xbf" },
		    { 0x1f600, "\xf0\x9f\x98\x80" },
		    { 0x10ffff, "\xf4\x8f\xbf\xbf" } };

	for (unsigned i = 0; i < sizeof enc / sizeof enc[0]; i++) {
		char u[4];
		unsigned n = utf8_put(u, enc[i].cp);
		CHECKF(n == strlen(enc[i].s) && !memcmp(u, enc[i].s, n), "U+%04X", enc[i].cp);
	}
	if (failures)
		return 1;
	printf("utf8_test: ok\n");
	return 0;
}
