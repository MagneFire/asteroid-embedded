/* A squashfs image: open it, walk the root and read what is in it. */
#include <stdint.h>
#include "asteroid.h"
#include "storage/squashfs.h"
#include "disk.h"

static struct squashfs fs;
static uint8_t buf[16384];

static void entry(const char *name, unsigned len, uint32_t ino, unsigned type, void *ctx)
{
}

static void visit(const struct squashfs_inode *in, unsigned depth)
{
	if ((in->mode & SQUASHFS_S_IFMT) == SQUASHFS_S_IFREG) {
		(void)squashfs_read(&fs, in, 0, buf, sizeof buf);
		(void)squashfs_read(&fs, in, in->size / 2, buf, sizeof buf);
	} else if ((in->mode & SQUASHFS_S_IFMT) == SQUASHFS_S_IFLNK) {
		(void)squashfs_readlink(&fs, in, (char *)buf, sizeof buf);
	} else if ((in->mode & SQUASHFS_S_IFMT) == SQUASHFS_S_IFDIR && depth < 3) {
		squashfs_list(&fs, in, entry, NULL);
	}
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct squashfs_inode in;
	disk_set(data, size);
	if (squashfs_open_lba(&fs, "fuzz", 0, disk_sectors))
		return 0;
	static const char *const paths[] = { "/", "/etc/os-release", "/usr/lib/../lib", "/a/b/c" };
	for (unsigned i = 0; i < sizeof paths / sizeof *paths; i++) {
		if (!squashfs_lookup(&fs, paths[i], &in))
			visit(&in, 0);
		if (!squashfs_lookup_nofollow(&fs, paths[i], &in))
			visit(&in, 0);
	}
	(void)squashfs_read_file(&fs, "/etc/os-release", buf, sizeof buf);
	return 0;
}
