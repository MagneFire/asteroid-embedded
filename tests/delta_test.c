/* Making files from valid and damaged deltas. */
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "check.h"
#include "lib/delta.h"

#define OUT_MAX 64
#define GUARD   0xa5

static const uint8_t old_file[] = "0123456789abcdef";
#define OLD_LEN 16u

static uint8_t delta[256];
static size_t delta_len;
static uint8_t out[OUT_MAX + 1];

static void put32(uint32_t value)
{
	for (unsigned i = 0; i < 4; i++)
		delta[delta_len++] = (uint8_t)(value >> 8 * i);
}

static void record(uint32_t add_len, uint32_t copy_len, int32_t seek)
{
	put32(add_len);
	put32(copy_len);
	put32((uint32_t)seek);
}

static void bytes(const char *data, size_t len)
{
	memcpy(delta + delta_len, data, len);
	delta_len += len;
}

static bool apply(size_t old_len, size_t out_len)
{
	/* Exact sizes, for the sanitizer to catch reads past the end. */
	uint8_t *old_copy = malloc(old_len + 1), *delta_copy = malloc(delta_len + 1);
	memcpy(old_copy + 1, old_file, old_len);
	memcpy(delta_copy + 1, delta, delta_len);
	const struct delta_bytes from = { old_copy + 1, old_len };
	const struct delta_bytes with = { delta_copy + 1, delta_len };
	memset(out, GUARD, sizeof out);
	bool applied = delta_apply(&from, &with, out, out_len);
	free(old_copy);
	free(delta_copy);
	CHECK(out[out_len] == GUARD);
	return applied;
}

static bool makes(const char *expected)
{
	return apply(OLD_LEN, strlen(expected)) && !memcmp(out, expected, strlen(expected));
}

static void test_records(void)
{
	delta_len = 0;
	CHECK(makes("") && apply(0, 0) && !apply(OLD_LEN, 1));

	record(4, 0, 0);
	bytes("\0\1\0\377", 4);
	CHECK(makes("0222"));

	delta_len = 0;
	record(2, 3, 12);
	bytes("\0\0new", 5);
	record(2, 0, -16);
	bytes("\0\0", 2);
	record(0, 1, 0);
	bytes("-", 1);
	record(16, 0, 0);
	bytes("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16);
	CHECK(makes("01newef-0123456789abcdef"));

	delta_len = 0;
	record(0, 3, 0);
	bytes("all", 3);
	CHECK(makes("all") && apply(0, 3));
	record(0, 0, 0);
	CHECK(makes("all"));
}

static void test_cut_off(void)
{
	delta_len = 0;
	record(2, 3, 12);
	bytes("\0\0new", 5);
	record(2, 1, 0);
	bytes("\0\0!", 3);
	CHECK(makes("01newef!"));
	size_t whole = delta_len;
	for (delta_len = 0; delta_len < whole; delta_len++)
		CHECK(!apply(OLD_LEN, 8));
	for (delta_len = whole; delta_len < whole + DELTA_RECORD_SIZE; delta_len++)
		CHECK(apply(OLD_LEN, 8) == (delta_len == whole));
	delta_len = whole;
	for (size_t out_len = 0; out_len < OUT_MAX; out_len++)
		CHECK(apply(OLD_LEN, out_len) == (out_len == 8));
	for (size_t old_len = 0; old_len < OLD_LEN; old_len++)
		CHECK(!apply(old_len, 8));
}

static void test_outside(void)
{
	static const struct {
		uint32_t add_len, copy_len;
		int32_t seek;
	} cases[] = {
		{ 17, 0, 0 },
		{ 0, 41, 0 },
		{ 1, 40, 0 },
		{ UINT32_MAX, 0, 0 },
		{ 0, UINT32_MAX, 0 },
		/* The sum overflows 32 bits. */
		{ UINT32_MAX, 1, 0 },
		{ 8, UINT32_MAX - 6, 0 },
		{ 0x80000000, 0x80000000, 0 },
		{ 4, 0, -5 },
		{ 4, 0, 13 },
		{ 0, 1, -1 },
		{ 0, 1, 17 },
		{ 0, 1, INT32_MAX },
		{ 0, 1, INT32_MIN },
	};

	for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
		static const char zeros[40];
		delta_len = 0;
		record(cases[i].add_len, cases[i].copy_len, cases[i].seek);
		bytes(zeros, sizeof zeros);
		for (size_t out_len = 0; out_len <= OUT_MAX; out_len++)
			CHECKF(!apply(OLD_LEN, out_len), "case %u", i);
	}

	/* A seek to the end is only wrong when a record follows. */
	delta_len = 0;
	record(4, 0, 12);
	bytes("\0\0\0\0", 4);
	CHECK(makes("0123"));
	record(1, 0, 0);
	bytes("\0", 1);
	CHECK(!apply(OLD_LEN, 5));
}

int main(void)
{
	test_records();
	test_cut_off();
	test_outside();
	if (failures)
		return 1;
	puts("delta_test: ok");
	return 0;
}
