/* An ext4 or ext2 filesystem image: open it, walk and read what it names. */
#include <stdint.h>
#include "asteroid.h"
#include "storage/ext4.h"
#include "disk.h"

static void entry(const char *name, unsigned len, uint32_t ino, unsigned type, void *ctx)
{
}

static int segment(uint32_t lba, uint32_t sectors, uint32_t buf_off, void *ctx)
{
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static struct ext4 fs;
	static uint8_t buf[8192];
	struct ext4_inode in;
	disk_set(data, size);
	if (ext4_open_lba(&fs, "fuzz", 0, disk_sectors))
		return 0;
	static const char *const paths[] = { "/", "/etc/os-release", "/usr/lib/../lib", "/a/b/c" };
	for (unsigned i = 0; i < sizeof paths / sizeof *paths; i++)
		if (!ext4_lookup(&fs, paths[i], &in)) {
			(void)ext4_read(&fs, &in, 0, buf, sizeof buf);
			ext4_list(&fs, &in, entry, NULL);
		}
	for (uint32_t ino = 1; ino < 24; ino++)
		if (!ext4_read_inode(&fs, ino, &in)) {
			uint64_t pblk, count;
			uint32_t flags;
			(void)ext4_map(&fs, &in, 0, &pblk, &count, &flags);
			(void)ext4_read(&fs, &in, in.size / 2, buf, sizeof buf);
			ext4_list(&fs, &in, entry, NULL);
		}
	ext4_walk(&fs, 0, 1 << 20, true, segment, NULL);
	return 0;
}
