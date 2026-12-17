/* The fuzz input as the eMMC the filesystem parsers read. */
#ifndef FUZZ_DISK_H
#define FUZZ_DISK_H
#include <stdint.h>
#include <string.h>
#include "storage/emmc.h"

static const uint8_t *disk;
static uint32_t disk_sectors;

int emmc_read(uint32_t lba, uint32_t n, void *buf)
{
	if (lba > disk_sectors || n > disk_sectors - lba)
		return -1;
	memcpy(buf, disk + (size_t)lba * EMMC_BLOCK, (size_t)n * EMMC_BLOCK);
	return 0;
}

static void disk_set(const uint8_t *data, size_t size)
{
	disk = data;
	disk_sectors = (uint32_t)(size / EMMC_BLOCK);
}
#endif
