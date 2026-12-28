/* The AsteroidOS root filesystem, found the way the AsteroidOS initramfs
 * finds it on userdata: a loop image at /asteroidos.ext4 or
 * <media>/asteroidos.ext4 (<media> = /media/0 if it exists, else /media),
 * otherwise userdata itself. It is only ever read. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "storage.h"

static struct ext4 userdata, loopfs;
static struct ext4 *root;
static char where[64];
static bool mounted;
static uint32_t mounted_gen;

static bool exists(struct ext4 *fs, const char *path, uint16_t type, struct ext4_inode *in)
{
	return !ext4_lookup(fs, path, in) && (in->mode & EXT4_S_IFMT) == type;
}

int storage_mount(void)
{
	if (mounted && emmc_get_card()->ready && emmc_get_card()->generation == mounted_gen)
		return 0;
	mounted = false;
	int ret = 0;
	if (!emmc_get_card()->ready && (ret = emmc_init(true)))
		return ret;
	if (!emmc_part_get_count() && (ret = emmc_part_scan()))
		return ret;
	uint32_t first, count;
	const char *part = board->userdata_part ? board->userdata_part : "userdata";
	if (emmc_part_find(part, &first, &count))
		return -ENODEV;
	if ((ret = ext4_open_lba(&userdata, part, first, count))) {
		log_printf("storage: %s: %s\n", part, ext4_strerror(ret));
		return ret;
	}
	struct ext4_inode in;
	const char *media = exists(&userdata, "/media/0", EXT4_S_IFDIR, &in) ? "/media/0" :
									       "/media";
	char path[48];
	snprintf(path, sizeof path, "%s/asteroidos.ext4", media);
	const char *p = exists(&userdata, "/asteroidos.ext4", EXT4_S_IFREG, &in) ?
				"/asteroidos.ext4" :
			exists(&userdata, path, EXT4_S_IFREG, &in) ? path :
								     NULL;
	if (p) {
		if ((ret = ext4_open_file(&loopfs, "rootfs", &userdata, &in))) {
			log_printf("storage: %s: %s\n", p, ext4_strerror(ret));
			return ret;
		}
		root = &loopfs;
		snprintf(where, sizeof where, "%s:%s", part, p);
	} else {
		root = &userdata;
		snprintf(where, sizeof where, "%s", part);
	}
	mounted = true;
	mounted_gen = emmc_get_card()->generation;
	log_printf("storage: AsteroidOS root filesystem on %s\n", where);
	return 0;
}

struct ext4 *storage_get_userdata(void)
{
	return mounted ? &userdata : NULL;
}

struct ext4 *storage_get_rootfs(void)
{
	return mounted ? root : NULL;
}

const char *storage_get_rootfs_where(void)
{
	return mounted ? where : "not mounted";
}

struct ext4 *storage_resolve(const char *path, const char **rest)
{
	if (storage_mount())
		return NULL;
	if (!strncmp(path, "userdata:", 9)) {
		*rest = path[9] ? path + 9 : "/";
		return &userdata;
	}
	*rest = *path ? path : "/";
	return root;
}
