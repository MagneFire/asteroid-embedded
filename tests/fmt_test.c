/* Host tests of the firmware's minimal snprintf/vsnprintf. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef snprintf
#undef vsnprintf
#include "asteroid.h"

static int failures;
#define CHECK(c)                                                                \
	do {                                                                    \
		if (!(c)) {                                                     \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); \
			failures++;                                             \
		}                                                               \
	} while (0)

int main(void)
{
	char buf[64];
	int r;

	/* Basic conversions, flags and width. */
	r = snprintf(buf, sizeof buf, "%c %s %d %i %u %04x %X %%", 'A', "hi", -42, 7, 9u, 0x2au,
		     0xbeafu);
	CHECK(r == (int)strlen(buf) && !strcmp(buf, "A hi -42 7 9 002a BEAF %"));

	r = snprintf(buf, sizeof buf, "%-5s|%5s|%04d", "ab", "ab", 12);
	CHECK(!strcmp(buf, "ab   |   ab|0012"));

	r = snprintf(buf, sizeof buf, "%d %s", INT_MIN, (const char *)NULL);
	CHECK(!strcmp(buf, "-2147483648 (null)"));

	/* h, hh, l and z length modifiers are ignored. */
	r = snprintf(buf, sizeof buf, "%hx %04hx %hhx %lu %zu", 0x1234u, 0xabu, 0xefu, 99u, 7u);
	CHECK(!strcmp(buf, "1234 00ab ef 99 7"));

	/* Fixed and dynamic precision on %s, including unterminated buffers. */
	char *raw = malloc(4);
	memcpy(raw, "abcd", 4);
	r = snprintf(buf, sizeof buf, "%.4s|%.*s|%.*s", raw, 3, raw, 0, raw);
	CHECK(!strcmp(buf, "abcd|abc|"));
	free(raw);

	r = snprintf(buf, sizeof buf, "%.*s|%.*s|%.5s", 10, "hi", -1, "neg", "hi");
	CHECK(!strcmp(buf, "hi|neg|hi"));

	/* Unknown specifier emits the rest verbatim and stops without shifting args. */
	r = snprintf(buf, sizeof buf, "a=%u %06o %s", 1u, 0755u, "nope");
	CHECK(!strcmp(buf, "a=1 %06o %s"));

	/* Trailing % does not walk past the terminator. */
	r = snprintf(buf, sizeof buf, "end%");
	CHECK(r == 4 && !strcmp(buf, "end%"));

	/* Truncation returns the full untruncated length. */
	r = snprintf(buf, 5, "abcdef");
	CHECK(r == 6 && !strcmp(buf, "abcd"));
	CHECK(snprintf(NULL, 0, "hello") == 5);

	printf("fmt_test: %d failures\n", failures);
	return failures ? 1 : 0;
}
