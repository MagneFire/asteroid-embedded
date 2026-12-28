#ifndef FAT_H
#define FAT_H
#include <stdint.h>
#include <stdbool.h>

#define FAT_BUF      4096u
#define FAT_ATTR_DIR 0x10u

struct fat_file {
	uint32_t cluster, size;
	uint8_t attr;
};

struct fat {
	const char *name;
	uint32_t first_lba, sectors;
	uint32_t sector_size, cluster_bytes, clusters, root_cluster;
	/* In eMMC blocks from the start of the volume. */
	uint32_t fat_lba, root_lba, root_blocks, data_lba;
	uint8_t bits;

	struct {
		uint32_t start, index, cluster;
	} pos;

	uint32_t fat_cached, buf_lba, buf_count;
	uint8_t fatblk[512] __attribute__((aligned(64)));
	uint8_t buf[FAT_BUF] __attribute__((aligned(64)));
};

int fat_open_lba(struct fat *volume, const char *name, uint32_t first_lba, uint32_t sectors)
	__attribute__((warn_unused_result));
int fat_lookup(struct fat *volume, const char *path, struct fat_file *file)
	__attribute__((warn_unused_result));
int fat_read(struct fat *volume, const struct fat_file *file, uint64_t off, void *buf, uint32_t len)
	__attribute__((warn_unused_result));
const char *fat_strerror(int err);
#endif
