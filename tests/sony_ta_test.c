/* Sony Trim Area unit parser and BT address reader against synthetic blocks. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "lib/inflate.h"
#include "storage/emmc.h"
#include "storage/sony_ta.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static struct emmc_info fake_card = { .ready = true };
static uint8_t fake_ta[4][256 * EMMC_BLOCK];
static uint32_t fake_ta_sectors = 1024;
static bool fake_ta_present = true;
static unsigned tail_reads;

void log_printf(const char *fmt, ...)
{
	(void)fmt;
}

const struct emmc_info *emmc_card(void)
{
	return &fake_card;
}

int emmc_init(bool fast)
{
	(void)fast;
	fake_card.ready = true;
	return 0;
}

unsigned emmc_part_count(void)
{
	return fake_ta_present ? 1u : 0u;
}

int emmc_part_scan(void)
{
	return 0;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	if (!fake_ta_present || strcmp(name, "ta") != 0)
		return -1;
	*first = 1000;
	*count = fake_ta_sectors;
	return 0;
}

int emmc_read(uint32_t lba, uint32_t n, void *buf)
{
	if (lba < 1000 || !n)
		return -1;
	uint32_t rel = lba - 1000;
	uint32_t blk = rel / 256;
	uint32_t off = rel % 256;
	if (blk >= 4 || off + n > 256)
		return -1;
	if (off > 0)
		tail_reads++;
	memcpy(buf, fake_ta[blk] + off * EMMC_BLOCK, n * EMMC_BLOCK);
	return 0;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t append_unit(uint8_t *blk, uint32_t off, uint32_t id, const uint8_t *data,
			    uint32_t len, uint32_t magic, uint32_t flags)
{
	put32(blk + off, id);
	put32(blk + off + 4, len);
	put32(blk + off + 8, magic);
	put32(blk + off + 12, flags);
	memcpy(blk + off + 16, data, len);
	return off + 16 + ((len + 3u) & ~3u);
}

static void sign_block(uint8_t *blk)
{
	put32(blk, SONY_TA_MAGIC);
	put32(blk + 4, adler32(1, blk + 8, 0x800 - 8));
}

int main(void)
{
	static uint8_t blk[0x1000];
	uint8_t out[16];

	/* Empty / wrong magic block fails header check. */
	memset(blk, 0xff, sizeof blk);
	CHECK(sony_ta_find_unit(blk, sizeof blk, SONY_TA_UNIT_BT, out, sizeof out) ==
	      SONY_TA_E_HEADER);
	CHECK(sony_ta_find_unit(blk, 0x400, SONY_TA_UNIT_BT, out, sizeof out) == SONY_TA_E_HEADER);

	/* Valid header with odd-length unit followed by two copies of BT unit (newest wins). */
	memset(blk, 0xff, sizeof blk);
	blk[8] = 2; /* partition */
	blk[9] = 0; /* non-active flag */
	blk[10] = 1;
	blk[11] = 0;
	const uint8_t odd[5] = { 1, 2, 3, 4, 5 };
	const uint8_t mac_old[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	const uint8_t mac_new[6] = { 0xc6, 0x2f, 0xf8, 0xe0, 0xd4, 0x44 };
	uint32_t off = 12;
	off = append_unit(blk, off, 100, odd, sizeof odd, SONY_TA_MAGIC, 0xffffffffu);
	off = append_unit(blk, off, SONY_TA_UNIT_BT, mac_old, sizeof mac_old, SONY_TA_MAGIC,
			  0xffffffffu);
	off = append_unit(blk, off, SONY_TA_UNIT_BT, mac_new, sizeof mac_new, SONY_TA_MAGIC,
			  0xffffffffu);
	/* A later unit with cleared flags is inactive and must not shadow the live copy. */
	off = append_unit(blk, off, SONY_TA_UNIT_BT, mac_old, sizeof mac_old, SONY_TA_MAGIC, 0u);
	(void)off;
	sign_block(blk);

	CHECK(sony_ta_find_unit(blk, sizeof blk, SONY_TA_UNIT_BT, out, sizeof out) == 6);
	CHECK(memcmp(out, mac_new, 6) == 0);
	CHECK(sony_ta_find_unit(blk, sizeof blk, 100, out, sizeof out) == 5);
	CHECK(memcmp(out, odd, 5) == 0);
	CHECK(sony_ta_find_unit(blk, sizeof blk, 9999, out, sizeof out) == SONY_TA_E_NOUNIT);
	CHECK(sony_ta_find_unit(blk, sizeof blk, SONY_TA_UNIT_BT, out, 4) == SONY_TA_E_TOOLARGE);

	/* Corrupting a byte inside the hashed window fails hash verification. */
	blk[20] ^= 1;
	CHECK(sony_ta_find_unit(blk, sizeof blk, SONY_TA_UNIT_BT, out, sizeof out) ==
	      SONY_TA_E_HASH);

	/* End-to-end BT reader: higher block number wins and bytes are reversed LSB->MSB. */
	memset(fake_ta, 0xff, sizeof fake_ta);
	fake_ta[0][8] = 2;
	fake_ta[0][9] = 0;
	fake_ta[0][10] = 1;
	fake_ta[0][11] = 0;
	append_unit(fake_ta[0], 12, SONY_TA_UNIT_BT, mac_old, sizeof mac_old, SONY_TA_MAGIC,
		    0xffffffffu);
	sign_block(fake_ta[0]);

	fake_ta[1][8] = 2;
	fake_ta[1][9] = 0;
	fake_ta[1][10] = 5;
	fake_ta[1][11] = 0;
	append_unit(fake_ta[1], 12, SONY_TA_UNIT_BT, mac_new, sizeof mac_new, SONY_TA_MAGIC,
		    0xffffffffu);
	sign_block(fake_ta[1]);

	/* Block 2 has wrong partition id and must be ignored even with higher number. */
	fake_ta[2][8] = 1;
	fake_ta[2][9] = 0;
	fake_ta[2][10] = 9;
	fake_ta[2][11] = 0;
	append_unit(fake_ta[2], 12, SONY_TA_UNIT_BT, mac_old, sizeof mac_old, SONY_TA_MAGIC,
		    0xffffffffu);
	sign_block(fake_ta[2]);

	uint8_t bt[6];
	const uint8_t want[6] = { 0x44, 0xd4, 0xe0, 0xf8, 0x2f, 0xc6 };
	CHECK(sony_ta_read_bt_addr(bt));
	CHECK(memcmp(bt, want, 6) == 0);
	CHECK(tail_reads == 0);

	/* Unit located past the initial 8 KiB prefix triggers the tail read. */
	memset(fake_ta, 0xff, sizeof fake_ta);
	fake_ta[0][8] = 2;
	fake_ta[0][9] = 0;
	fake_ta[0][10] = 7;
	fake_ta[0][11] = 0;
	static uint8_t filler[0x2200];
	memset(filler, 0x5a, sizeof filler);
	uint32_t boff =
		append_unit(fake_ta[0], 12, 200, filler, sizeof filler, SONY_TA_MAGIC, 0xffffffffu);
	append_unit(fake_ta[0], boff, SONY_TA_UNIT_BT, mac_new, sizeof mac_new, SONY_TA_MAGIC,
		    0xffffffffu);
	sign_block(fake_ta[0]);
	CHECK(sony_ta_read_bt_addr(bt));
	CHECK(memcmp(bt, want, 6) == 0);
	CHECK(tail_reads == 1);

	/* Partition smaller than four 128 KiB blocks is rejected. */
	fake_ta_sectors = 512;
	CHECK(!sony_ta_read_bt_addr(bt));
	fake_ta_sectors = 1024;

	fake_ta_present = false;
	CHECK(!sony_ta_read_bt_addr(bt));

	if (!failures)
		printf("sony_ta: ok\n");
	return failures != 0;
}
