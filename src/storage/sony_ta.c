/* The factory Bluetooth address on tetra, which Sony's tad_static hands
 * Android from the trim area. Only the first four blocks are in use,
 * MiscTA's units in them; a unit rewritten in place leaves the old copy
 * with flags cleared and appends a new one, and of two blocks holding
 * it the one with the higher number is the newer. The address is
 * stored least significant byte first. */
#include <string.h>
#include "asteroid.h"
#include "emmc.h"
#include "lib/inflate.h"
#include "sony_ta.h"

#define HEADER        12u
#define UNIT_HEADER   16u
#define HASHED_END    0x800u
#define UNIT_LIVE     0xffffffffu
#define PART_MISC     2u
#define TA_BLOCKS     4u
#define BLOCK_SECTORS 256u
#define READ_SECTORS  16u

static uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

int sony_ta_find_unit(const uint8_t *block, uint32_t block_len, uint32_t unit_id, uint8_t *out,
		      uint32_t max_len)
{
	if (block_len < HASHED_END || le32(block) != SONY_TA_MAGIC)
		return SONY_TA_E_HEADER;
	if (adler32(1, block + 8, HASHED_END - 8) != le32(block + 4))
		return SONY_TA_E_HASH;
	const uint8_t *found = NULL;
	uint32_t found_size = 0;
	for (uint32_t off = HEADER; off + UNIT_HEADER <= block_len;) {
		const uint8_t *u = block + off;
		uint32_t size = le32(u + 4);
		if (le32(u + 8) != SONY_TA_MAGIC || size > block_len - off - UNIT_HEADER)
			break;
		if (le32(u) == unit_id && le32(u + 12) == UNIT_LIVE) {
			found = u + UNIT_HEADER;
			found_size = size;
		}
		off += UNIT_HEADER + ((size + 3) & ~3u);
	}
	if (!found)
		return SONY_TA_E_NOUNIT;
	if (found_size > max_len)
		return SONY_TA_E_TOOLARGE;
	memcpy(out, found, found_size);
	return (int)found_size;
}

static uint8_t buf[BLOCK_SECTORS * EMMC_BLOCK] __attribute__((aligned(64)));

static bool block_truncated(const uint8_t *block, uint32_t len)
{
	if (len < HASHED_END || le32(block) != SONY_TA_MAGIC)
		return false;
	for (uint32_t off = HEADER; off + UNIT_HEADER <= len;) {
		const uint8_t *u = block + off;
		uint32_t size = le32(u + 4);
		if (le32(u + 8) != SONY_TA_MAGIC)
			return false;
		if (size > len - off - UNIT_HEADER)
			return true;
		off += UNIT_HEADER + ((size + 3) & ~3u);
		if (off + UNIT_HEADER > len)
			return true;
	}
	return true;
}

bool sony_ta_read_bt_addr(uint8_t addr[6])
{
	uint32_t first, count;
	int ret;
	if ((!emmc_card()->ready && (ret = emmc_init(true))) ||
	    (!emmc_part_count() && (ret = emmc_part_scan())) ||
	    (ret = emmc_part_find("ta", &first, &count))) {
		log_printf("ta: no partition (%d)\n", ret);
		return false;
	}
	if (count < TA_BLOCKS * BLOCK_SECTORS) {
		log_printf("ta: %lu sectors, too small\n", (unsigned long)count);
		return false;
	}
	uint8_t raw[6], unit[8];
	int best = -1;
	for (uint32_t i = 0; i < TA_BLOCKS; i++) {
		uint32_t lba = first + i * BLOCK_SECTORS;
		uint32_t have = READ_SECTORS * EMMC_BLOCK;
		if ((ret = emmc_read(lba, READ_SECTORS, buf))) {
			log_printf("ta: block %lu: read %d\n", (unsigned long)i, ret);
			continue;
		}
		if (buf[8] != PART_MISC || buf[9])
			continue;
		if (block_truncated(buf, have)) {
			if ((ret = emmc_read(lba + READ_SECTORS, BLOCK_SECTORS - READ_SECTORS,
					     buf + have))) {
				log_printf("ta: block %lu tail: read %d\n", (unsigned long)i, ret);
				continue;
			}
			have = sizeof buf;
		}
		int number = buf[10] | buf[11] << 8;
		ret = sony_ta_find_unit(buf, have, SONY_TA_UNIT_BT, unit, sizeof unit);
		if (ret == 6 && number > best) {
			best = number;
			memcpy(raw, unit, 6);
		}
	}
	if (best < 0) {
		log_printf("ta: no address unit\n");
		return false;
	}
	for (unsigned i = 0; i < 6; i++)
		addr[i] = raw[5 - i];
	log_printf("ta: bt address %02x:%02x:%02x:%02x:%02x:%02x from block %d\n", addr[0], addr[1],
		   addr[2], addr[3], addr[4], addr[5], best);
	return true;
}
