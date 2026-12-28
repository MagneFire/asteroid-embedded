/* The firmware's console box and log read over a made-up link to its
 * SRAM. */
#include <stdio.h>
#include <string.h>
#include "lib/swd_box.h"
#include "check.h"

#define LOG_BASE 0x1005b000u
#define CONSOLE  0x4000u
#define CAP      (CONSOLE - 12)

static uint8_t sram[SWD_SRAM_END - SWD_SRAM_BASE];
static unsigned reads;
/* After this many reads the writer adds bytes to the log, 0 for never. */
static unsigned move_at, moved;

/* The firmware's side of the NOR requests: a chunk of a made-up NOR of
 * nor_size bytes at NOR_AT, or at bad_at. */
#define NOR_AT 0x10020000u
static uint32_t nor_size, bad_at;

static uint32_t *word(uint32_t a)
{
	return (uint32_t *)(sram + (a - SWD_SRAM_BASE));
}

static void log_append(const char *s)
{
	uint32_t *h = word(LOG_BASE);
	for (; *s; s++) {
		sram[LOG_BASE + 12 - SWD_SRAM_BASE + h[1]] = (uint8_t)*s;
		h[1] = (h[1] + 1) % CAP;
		if (h[2] < CAP)
			h[2]++;
	}
}

static int rd(void *ctx, uint32_t a, uint32_t *v)
{
	if (a < SWD_SRAM_BASE || a >= SWD_SRAM_END)
		return -1;
	if (move_at && ++reads == move_at)
		for (unsigned i = 0; i < moved; i++)
			log_append("+");
	*v = *word(a);
	return 0;
}

static int wr(void *ctx, uint32_t a, uint32_t v)
{
	if (a < SWD_SRAM_BASE || a >= SWD_SRAM_END)
		return -1;
	*word(a) = v;
	return 0;
}

static void nap(void *ctx, uint32_t us)
{
}

static void nor_answer(void)
{
	uint32_t *ask = word(SWD_BOX_BASE + SWD_BOX_NOR);
	if ((*ask & 0xff000000u) != 0x4e000000u)
		return;
	uint32_t nor_off = *ask & 0xffffffu;
	if (nor_off + SWD_NOR_CHUNK > nor_size) {
		*ask = 0;
		return;
	}
	for (uint32_t i = 0; i < SWD_NOR_CHUNK; i++)
		sram[NOR_AT - SWD_SRAM_BASE + i] = (uint8_t)((nor_off + i) * 7 >> 3);
	*ask = bad_at ? bad_at : NOR_AT;
}

static const struct swd_link link = { .read = rd, .write = wr, .sleep_us = nap };

static char got[0x8000];
static size_t got_len;

static void sink(const char *s, size_t n, void *ctx)
{
	if (got_len + n < sizeof got) {
		memcpy(got + got_len, s, n);
		got_len += n;
		got[got_len] = 0;
	}
}

static void box_init(void)
{
	memset(sram, 0, sizeof sram);
	uint32_t *b = word(SWD_BOX_BASE);
	b[0] = SWD_BOX_MAGIC;
	b[1] = 1;
	b[2] = LOG_BASE;
	b[3] = CONSOLE + 2 * SWD_LOG_RECORD;
	b[8] = SWD_BOX_IN_SIZE;
	b[9] = SWD_BOX_OUT_SIZE;
	uint32_t *h = word(LOG_BASE);
	h[0] = SWD_LOG_SIG;
	h = word(LOG_BASE + CONSOLE);
	h[0] = SWD_LOG_SIG;
}

static uint32_t buf[SWD_LOG_MAX / 4];

static const char *read_log(bool record)
{
	struct swd_box b;
	got_len = 0;
	got[0] = 0;
	const char *why = swd_box_read(&link, &b);
	return why ? why : swd_box_log(&link, &b, record, buf, sink, NULL);
}

int main(void)
{
	struct swd_box b;
	CHECK(swd_box_read(&link, &b) != NULL && b.magic == 0);

	box_init();
	CHECK(swd_box_read(&link, &b) == NULL && b.log_base == LOG_BASE &&
	      b.log_console == CONSOLE);
	log_append("hello\n");
	CHECK(read_log(false) == NULL && !strcmp(got, "hello\n"));

	/* The fault record after the console. */
	uint32_t *rec = word(LOG_BASE + CONSOLE);
	rec[2] = 5;
	memcpy(rec + 3, "fault", 5);
	CHECK(read_log(true) == NULL && !strcmp(got, "fault"));

	/* A full ring comes out oldest first. */
	for (unsigned i = 0; i < CAP / 8 + 3; i++)
		log_append("abcdefg\n");
	CHECK(read_log(false) == NULL && got_len == CAP);
	CHECK(!memcmp(got + got_len - 8, "abcdefg\n", 8));
	CHECK(word(LOG_BASE)[1] != 0);

	/* Written to while read: the oldest bytes the writer may have
	 * reached are left out. */
	static char before[CAP];
	read_log(false);
	memcpy(before, got, CAP);
	reads = 0;
	moved = 5;
	move_at = 20; /* past the box and the first header */
	CHECK(read_log(false) == NULL && got_len == CAP - 5 && !memcmp(got, before + 5, CAP - 5));
	move_at = 0;

	/* Its sizes are checked before anything in it is used. */
	word(SWD_BOX_BASE)[9] = 2048;
	CHECK(swd_box_read(&link, &b) != NULL);
	word(SWD_BOX_BASE)[9] = SWD_BOX_OUT_SIZE;
	word(SWD_BOX_BASE)[2] = 0x10000000u;
	CHECK(swd_box_read(&link, &b) != NULL);
	word(SWD_BOX_BASE)[2] = LOG_BASE;
	word(SWD_BOX_BASE)[7] = SWD_BOX_OUT_SIZE;
	CHECK(swd_box_read(&link, &b) != NULL);
	word(SWD_BOX_BASE)[7] = 0;
	word(SWD_BOX_BASE)[1] = 2;
	CHECK(swd_box_read(&link, &b) != NULL);
	word(SWD_BOX_BASE)[1] = 1;

	/* Input goes in up to one short of the tail. */
	uint8_t *in = sram + (SWD_BOX_BASE - SWD_SRAM_BASE) + 64;
	word(SWD_BOX_BASE)[4] = SWD_BOX_IN_SIZE - 2;
	word(SWD_BOX_BASE)[5] = 1;
	CHECK(swd_box_put(&link, 'a') == 0 && swd_box_put(&link, 'b') == 0);
	CHECK(swd_box_put(&link, 'c') == 1);
	CHECK(in[SWD_BOX_IN_SIZE - 2] == 'a' && in[SWD_BOX_IN_SIZE - 1] == 'b' &&
	      word(SWD_BOX_BASE)[4] == 0);

	/* Output is taken across the ring's end and its tail moved on. */
	uint8_t *out = sram + (SWD_BOX_BASE - SWD_SRAM_BASE) + 64 + SWD_BOX_IN_SIZE;
	memcpy(out + SWD_BOX_OUT_SIZE - 3, "xyz", 3);
	memcpy(out, "12", 2);
	word(SWD_BOX_BASE)[7] = SWD_BOX_OUT_SIZE - 3;
	word(SWD_BOX_BASE)[6] = 2;
	got_len = 0;
	CHECK(swd_box_drain(&link, sink, NULL) == 0 && got_len == 5 && !memcmp(got, "xyz12", 5));
	CHECK(word(SWD_BOX_BASE)[7] == 2);

	CHECK(swd_box_attach(&link, true) == 0 && word(SWD_BOX_BASE)[10] == 1);
	CHECK(swd_box_attach(&link, false) == 0 && word(SWD_BOX_BASE)[10] == 0);

	/* The NOR: asked for, pending until the firmware answers with where
	 * it put the chunk. */
	uint32_t *ask = word(SWD_BOX_BASE + SWD_BOX_NOR), addr = 0;
	nor_size = 0x400000;
	CHECK(swd_box_nor_ask(&link, 0x3ffc00) == 0 && *ask == (0x4e000000u | 0x3ffc00));
	CHECK(swd_box_nor_answer(&link, 0x3ffc00, &addr) == 1);
	nor_answer();
	CHECK(swd_box_nor_answer(&link, 0x3ffc00, &addr) == 0 && addr == NOR_AT);
	CHECK(sram[NOR_AT - SWD_SRAM_BASE + 5] == (uint8_t)((0x3ffc00 + 5) * 7 >> 3));

	/* Past its end the firmware answers 0; an offset off a chunk or past
	 * 16 MiB is not asked for. */
	CHECK(swd_box_nor_ask(&link, 0x400000) == 0);
	nor_answer();
	CHECK(swd_box_nor_answer(&link, 0x400000, &addr) == SWD_ERR_REFUSED && *ask == 0);
	CHECK(swd_box_nor_ask(&link, 0x200) == SWD_ERR_REFUSED && *ask == 0);
	CHECK(swd_box_nor_ask(&link, SWD_NOR_END) == SWD_ERR_REFUSED && *ask == 0);

	/* An answer outside SRAM is not read from. */
	bad_at = 0xc000;
	CHECK(swd_box_nor_ask(&link, 0) == 0);
	nor_answer();
	CHECK(swd_box_nor_answer(&link, 0, &addr) == SWD_ERR_REFUSED);
	bad_at = 0;

	CHECK(swd_box_nor_stop(&link) == 0 && *ask == 0);

	printf("%s\n", failures ? "swd_box_test: FAILED" : "swd_box_test: ok");
	return failures ? 1 : 0;
}
