#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "asteroid.h"

/* Only aligned word accesses: these also copy to and from device memory,
 * where an unaligned access faults. */
static inline __attribute__((always_inline)) void copy_tail(uint8_t *dp, const uint8_t *sp,
							    size_t n)
{
	if (!(((uintptr_t)dp | (uintptr_t)sp) & 3))
		for (; n >= 4; n -= 4, dp += 4, sp += 4)
			*(uint32_t *)dp = *(const uint32_t *)sp;
	while (n--)
		*dp++ = *sp++;
}

/* From a source off by 1 to 3 bytes from a word: each word written is
 * put together from two aligned ones read, the last of which may hold
 * bytes past the source's end. */
static void copy_shifted(uint32_t *d, const uint8_t *s, size_t words)
{
	unsigned off = (uintptr_t)s & 3, lo = off * 8, hi = 32 - lo;
	const uint32_t *w = (const uint32_t *)(s - off);
	uint32_t cur = *w++;
	for (; words >= 4; words -= 4, d += 4, w += 4) {
		uint32_t a = w[0], b = w[1], c = w[2], e = w[3];
		d[0] = cur >> lo | a << hi;
		d[1] = a >> lo | b << hi;
		d[2] = b >> lo | c << hi;
		d[3] = c >> lo | e << hi;
		cur = e;
	}
	for (; words; words--) {
		uint32_t a = *w++;
		*d++ = cur >> lo | a << hi;
		cur = a;
	}
}

/* Out of line, so a short copy does not save the registers these use. */
static void *__attribute__((noinline)) copy_long(void *d, const void *s, size_t n)
{
	uint8_t *dp = d;
	const uint8_t *sp = s;
	for (; (uintptr_t)dp & 3; n--)
		*dp++ = *sp++;
	if ((uintptr_t)sp & 3) {
		size_t words = n / 4;
		copy_shifted((uint32_t *)dp, sp, words);
		dp += words * 4;
		sp += words * 4;
		n -= words * 4;
	} else {
		for (; n >= 32; n -= 32) {
#if __ARM_ARCH_ISA_THUMB == 2
			__asm__ volatile("ldmia %1!, {r3, r4, r5, r6, r8, r9, r10, r12}\n\t"
					 "stmia %0!, {r3, r4, r5, r6, r8, r9, r10, r12}"
					 : "+r"(dp), "+r"(sp)
					 :
					 : "r3", "r4", "r5", "r6", "r8", "r9", "r10", "r12",
					   "memory");
#else
			for (int k = 0; k < 32; k++)
				*dp++ = *sp++;
#endif
		}
	}
	copy_tail(dp, sp, n);
	return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
	if (n >= 32 || (n >= 8 && (((uintptr_t)d | (uintptr_t)s) & 3)))
		return copy_long(d, s, n);
	copy_tail(d, s, n);
	return d;
}

void *memmove(void *d, const void *s, size_t n)
{
	uint8_t *dp = d;
	const uint8_t *sp = s;
	if (dp <= sp || dp >= sp + n)
		return memcpy(d, s, n);
	dp += n;
	sp += n;
	if (n >= 8 && (((uintptr_t)dp ^ (uintptr_t)sp) & 3) == 0) {
		for (; (uintptr_t)dp & 3; n--)
			*--dp = *--sp;
		uint32_t *dw = (uint32_t *)dp;
		const uint32_t *sw = (const uint32_t *)sp;
		for (; n >= 4; n -= 4)
			*--dw = *--sw;
		dp = (uint8_t *)dw;
		sp = (const uint8_t *)sw;
	}
	while (n--)
		*--dp = *--sp;
	return d;
}

void *memset(void *d, int c, size_t n)
{
	uint8_t *dp = d;
	if (n >= 8) {
		for (; (uintptr_t)dp & 3; n--)
			*dp++ = (uint8_t)c;
		uint32_t v = (uint8_t)c * 0x01010101u, *w = (uint32_t *)dp;
		for (; n >= 32; n -= 32) {
#if __ARM_ARCH_ISA_THUMB == 2
			__asm__ volatile(
				"mov r3, %1\n\tmov r4, %1\n\tmov r5, %1\n\tmov r6, %1\n\t"
				"stmia %0!, {r3, r4, r5, r6}\n\tstmia %0!, {r3, r4, r5, r6}"
				: "+r"(w)
				: "r"(v)
				: "r3", "r4", "r5", "r6", "memory");
#else
			for (int k = 0; k < 8; k++)
				*w++ = v;
#endif
		}
		for (; n >= 4; n -= 4)
			*w++ = v;
		dp = (uint8_t *)w;
	}
	while (n--)
		*dp++ = (uint8_t)c;
	return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	for (; n; n--, x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}

int bcmp(const void *a, const void *b, size_t n)
{
	return memcmp(a, b, n);
}

void *memchr(const void *s, int c, size_t n)
{
	for (const uint8_t *p = s; n; n--, p++)
		if (*p == (uint8_t)c)
			return (void *)p;
	return NULL;
}

size_t strlen(const char *s)
{
	const char *p = s;
	while (*p)
		p++;
	return (size_t)(p - s);
}

size_t strnlen(const char *s, size_t n)
{
	size_t i = 0;
	while (i < n && s[i])
		i++;
	return i;
}

int strcmp(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return (uint8_t)*a - (uint8_t)*b;
}

char *strcpy(char *d, const char *s)
{
	char *r = d;
	while ((*d++ = *s++))
		;
	return r;
}

char *strchr(const char *s, int c)
{
	for (; *s; s++)
		if (*s == (char)c)
			return (char *)s;
	return c ? NULL : (char *)s;
}

unsigned long strtoul(const char *s, char **end, int base)
{
	unsigned long v = 0;
	while (*s == ' ')
		s++;
	if (base == 0) {
		if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
			base = 16;
			s += 2;
		} else
			base = 10;
	} else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		s += 2;
	for (;; s++) {
		int d;
		if (*s >= '0' && *s <= '9')
			d = *s - '0';
		else if (*s >= 'a' && *s <= 'f')
			d = *s - 'a' + 10;
		else if (*s >= 'A' && *s <= 'F')
			d = *s - 'A' + 10;
		else
			break;
		if (d >= base)
			break;
		v = v * base + (unsigned long)d;
	}
	if (end)
		*end = (char *)s;
	return v;
}

int strncmp(const char *a, const char *b, size_t n)
{
	for (; n; n--, a++, b++) {
		if (*a != *b || !*a)
			return (uint8_t)*a - (uint8_t)*b;
	}
	return 0;
}
