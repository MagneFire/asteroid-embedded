/* Sony's trim area as the "ta" partition, and its first block looked up by unit. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "lib/inflate.h"
#include "storage/sony_ta.h"
#include "disk.h"

static struct emmc_info card = { .ready = true };

const struct emmc_info *emmc_get_card(void)
{
	return &card;
}

int emmc_init(bool fast)
{
	return 0;
}

unsigned emmc_part_get_count(void)
{
	return 1;
}

int emmc_part_scan(void)
{
	return 0;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	if (strcmp(name, "ta"))
		return -1;
	*first = 0;
	*count = disk_sectors;
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	uint8_t out[64], addr[6];
	disk_set(data, size);
	sony_ta_read_bt_addr(addr);
	if (size > (1u << 20))
		return 0;
	uint8_t *block = malloc(size ? size : 1);
	if (!block)
		return 0;
	/* The hash over the header is what a mutated block fails first, so it is made right. */
	if (size)
		memcpy(block, data, size);
	if (size >= 0x800 && block[0] == 0xc1 && block[1] == 0xe9 && block[2] == 0xf8 &&
	    block[3] == 0x3b) {
		uint32_t sum = adler32(1, block + 8, 0x800 - 8);
		memcpy(block + 4, &sum, 4);
	}
	sony_ta_find_unit(block, (uint32_t)size, SONY_TA_UNIT_BT, out, sizeof out);
	free(block);
	return 0;
}
