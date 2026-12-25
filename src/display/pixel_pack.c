/* Lines of RGB565 packed for a panel that takes the high byte first, or
 * 8 bits of grey. RGB565 goes to word aligned addresses, greys at least
 * to even ones. */
#include "display/pixel_pack.h"
#ifdef __thumb2__
#include <arm_acle.h>
#endif

#pragma GCC optimize("O2")

typedef uint32_t __attribute__((may_alias)) word;
typedef uint16_t __attribute__((may_alias)) half;

static inline __attribute__((always_inline)) uint32_t load_pair(const uint16_t **pixels)
{
	uint32_t pair;
	__builtin_memcpy(&pair, *pixels, sizeof pair);
	*pixels += 2;
	return pair;
}

static inline __attribute__((always_inline)) bool over_two(uint32_t pair)
{
#ifdef __thumb2__
	return __uqsub16(pair, 0x00020002);
#else
	return (pair & 0xffff) > 2 || pair >> 16 > 2;
#endif
}

/* Drawing gives greys with red and blue up to one step off green's. */
static inline __attribute__((always_inline)) bool pair_is_grey(uint32_t pair)
{
	const uint32_t low_bits = 0x001f001f, ones = 0x00010001;
	uint32_t red = pair >> 11 & low_bits, half_green = pair >> 6 & low_bits;
	return red == (pair & low_bits) && !over_two(red + ones - half_green);
}

static inline __attribute__((always_inline)) uint32_t pair_to_grey(uint32_t pair)
{
	uint32_t greys = (pair >> 5 & 0x003f003fu) << 2 | (pair >> 9 & 0x00030003u);
	return (greys | greys >> 8) & 0xffff;
}

/* Four pairs by load multiple, which GCC does not use here: pixels is word
 * aligned. */
static inline __attribute__((always_inline)) void load_pairs(const uint16_t **pixels,
							     uint32_t pairs[4])
{
#ifdef __thumb2__
	register uint32_t first __asm__("r4");
	register uint32_t second __asm__("r5");
	register uint32_t third __asm__("r6");
	register uint32_t fourth __asm__("r8");
	__asm__ volatile("ldmia	%[from]!, {%0, %1, %2, %3}"
			 : "=r"(first), "=r"(second), "=r"(third),
			   "=r"(fourth), [from] "+r"(*pixels)
			 :
			 : "memory");
	pairs[0] = first;
	pairs[1] = second;
	pairs[2] = third;
	pairs[3] = fourth;
#else
	for (unsigned i = 0; i < 4; i++)
		pairs[i] = load_pair(pixels);
#endif
}

static inline __attribute__((always_inline)) bool all_same(const uint32_t pairs[4], uint32_t pair)
{
#ifdef __thumb2__
	__asm__ goto("cmp	%0, %4\n\t"
		     "ittt	eq\n\t"
		     "cmpeq	%1, %4\n\t"
		     "cmpeq	%2, %4\n\t"
		     "cmpeq	%3, %4\n\t"
		     "bne	%l[differ]"
		     :
		     : "r"(pairs[0]), "r"(pairs[1]), "r"(pairs[2]), "r"(pairs[3]), "r"(pair)
		     : "cc"
		     : differ);
	return true;
differ:
	return false;
#else
	return pairs[0] == pair && pairs[1] == pair && pairs[2] == pair && pairs[3] == pair;
#endif
}

struct packed {
	uint32_t pair, bits;
};

static inline __attribute__((always_inline)) bool pack_pair(struct packed *last, uint32_t pair)
{
	if (pair == last->pair)
		return true;
	if (!pair_is_grey(pair))
		return false;
	*last = (struct packed){ pair, pair_to_grey(pair) };
	return true;
}

__attribute__((noinline)) bool pack_grey(uint8_t *bytes, const uint16_t *pixels, uint32_t count)
{
	half *out = (half *)bytes;
	struct packed last = { 0, 0 };
	if (count && (uintptr_t)out & 2) {
		if (!pack_pair(&last, load_pair(&pixels)))
			return false;
		*out++ = (half)last.bits;
		count -= 2;
	}
	word *words = (word *)out;
	uint32_t blocks = (uintptr_t)pixels & 2 ? 0 : count / 8;
	for (count -= blocks * 8; blocks; blocks--, words += 2) {
		uint32_t pairs[4];
		load_pairs(&pixels, pairs);
		if (all_same(pairs, last.pair)) {
			words[0] = words[1] = last.bits | last.bits << 16;
			continue;
		}
		if (!pack_pair(&last, pairs[0]))
			return false;
		uint32_t bits = last.bits;
		if (!pack_pair(&last, pairs[1]))
			return false;
		words[0] = bits | last.bits << 16;
		if (!pack_pair(&last, pairs[2]))
			return false;
		bits = last.bits;
		if (!pack_pair(&last, pairs[3]))
			return false;
		words[1] = bits | last.bits << 16;
	}
	for (out = (half *)words; count; count -= 2) {
		if (!pack_pair(&last, load_pair(&pixels)))
			return false;
		*out++ = (half)last.bits;
	}
	return true;
}

static inline __attribute__((always_inline)) uint32_t swap16(uint32_t pair)
{
	return (pair & 0x00ff00ffu) << 8 | (pair >> 8 & 0x00ff00ffu);
}

/* Two pixels at a time are swapped in one word, eight a pass by load and
 * store multiple where the line is word aligned (GCC does not use them
 * here). */
__attribute__((noinline)) void pack_rgb565(uint8_t *bytes, const uint16_t *pixels, uint32_t count)
{
	word *out = (word *)bytes;
#ifdef __thumb2__
	if (!((uintptr_t)pixels & 2) && count >= 8) {
		uint32_t blocks = count / 8;
		count %= 8;
		__asm__ volatile("1:	ldmia	%[from]!, {r4, r5, r6, r7}\n\t"
				 "rev16	r4, r4\n\t"
				 "rev16	r5, r5\n\t"
				 "rev16	r6, r6\n\t"
				 "rev16	r7, r7\n\t"
				 "stmia	%[to]!, {r4, r5, r6, r7}\n\t"
				 "subs	%[blocks], %[blocks], #1\n\t"
				 "bne	1b"
				 : [from] "+r"(pixels), [to] "+r"(out), [blocks] "+r"(blocks)
				 :
				 : "r4", "r5", "r6", "r7", "cc", "memory");
	}
#endif
	for (; count; count -= 2)
		*out++ = swap16(load_pair(&pixels));
}

/* From the end, as out can be greys. */
void pack_grey_as_rgb565(uint8_t *out, const uint8_t *greys, uint32_t count)
{
	while (count--) {
		uint32_t grey = greys[count];
		out[2 * count] = (uint8_t)((grey & 0xf8) | grey >> 5);
		out[2 * count + 1] = (uint8_t)((grey & 0x1c) << 3 | grey >> 3);
	}
}
