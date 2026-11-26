#include <stdio.h>
#include <string.h>

#undef memcpy
#define memcpy fw_memcpy
#undef memmove
#define memmove fw_memmove
#undef memset
#define memset fw_memset
#undef memcmp
#define memcmp fw_memcmp
#undef bcmp
#define bcmp fw_bcmp
#undef memchr
#define memchr fw_memchr
#undef strlen
#define strlen fw_strlen
#undef strnlen
#define strnlen fw_strnlen
#undef strcmp
#define strcmp fw_strcmp
#undef strcpy
#define strcpy fw_strcpy
#undef strchr
#define strchr fw_strchr
#undef strtoul
#define strtoul fw_strtoul
#undef strncmp
#define strncmp fw_strncmp
#include "../src/lib/libc.c"
#undef memcpy
#undef memmove
#undef memset

static int failures;
#define CHECK(x, ...)                                                 \
	do {                                                          \
		if (!(x)) {                                           \
			printf("%s:%d: %s:", __FILE__, __LINE__, #x); \
			printf(__VA_ARGS__);                          \
			printf("\n");                                 \
			failures++;                                   \
		}                                                     \
	} while (0)

#define SIZE 512
static uint8_t buf[SIZE], want[SIZE], src[SIZE];

static void fill(uint8_t *p, unsigned seed)
{
	for (unsigned i = 0; i < SIZE; i++)
		p[i] = (uint8_t)(i * 7 + seed * 13 + 1);
}

int main(void)
{
	fill(src, 3);
	for (unsigned d = 0; d < 8; d++)
		for (unsigned s = 0; s < 8; s++)
			for (unsigned n = 0; n < 300; n++) {
				fill(buf, 1);
				fill(want, 1);
				for (unsigned i = 0; i < n; i++)
					want[64 + d + i] = src[64 + s + i];
				void *r = fw_memcpy(buf + 64 + d, src + 64 + s, n);
				CHECK(r == buf + 64 + d, " memcpy return");
				CHECK(!memcmp(buf, want, SIZE), " memcpy d %u s %u n %u", d, s, n);
			}

	for (unsigned d = 0; d < 8; d++)
		for (int gap = -20; gap <= 20; gap++)
			for (unsigned n = 0; n < 200; n++) {
				fill(buf, 2);
				fill(want, 2);
				unsigned to = 128 + d, from = (unsigned)((int)to + gap);
				uint8_t tmp[SIZE];
				for (unsigned i = 0; i < n; i++)
					tmp[i] = want[from + i];
				for (unsigned i = 0; i < n; i++)
					want[to + i] = tmp[i];
				void *r = fw_memmove(buf + to, buf + from, n);
				CHECK(r == buf + to, " memmove return");
				CHECK(!memcmp(buf, want, SIZE), " memmove d %u gap %d n %u", d, gap,
				      n);
			}

	for (unsigned d = 0; d < 8; d++)
		for (unsigned n = 0; n < 300; n++) {
			int c = n % 2 ? 0xa5 : 0x1ff;
			fill(buf, 4);
			fill(want, 4);
			for (unsigned i = 0; i < n; i++)
				want[64 + d + i] = (uint8_t)c;
			void *r = fw_memset(buf + 64 + d, c, n);
			CHECK(r == buf + 64 + d, " memset return");
			CHECK(!memcmp(buf, want, SIZE), " memset d %u n %u", d, n);
		}

	if (failures)
		printf("libc_test: %d failures\n", failures);
	else
		printf("libc_test: ok\n");
	return failures != 0;
}
