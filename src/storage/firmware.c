/* Vendor firmware: the GPU microcode, the Bluetooth patch and the like
 * are read from the watch's Android system or vendor partition, where its own
 * software keeps them, so none of it is part of this image. The
 * partition is ext4 on some watches and squashfs on others. The board
 * lists the directories to look in. Each file is read once into a fixed
 * pool and kept there. Another partition is not tried as squashfs, whose
 * buffers are large. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "storage/firmware.h"
#include "storage.h"
#include "squashfs.h"
#include "fat.h"

#define POOL_SIZE (128u * 1024)
#define MAX_FILES 6

enum kind {
	V_CLOSED,
	V_EXT4,
	V_SQUASH,
	V_FAT
};

struct vol {
	const char *part;
	enum kind kind;
	/* The last file looked up: a caller reads one file in many pieces,
	 * and each lookup reads directory blocks again. */
	char last[64];

	union {
		struct ext4 ext4;
		struct fat fat;
	} fs;

	union {
		struct ext4_inode ext4;
		struct squashfs_inode squash;
		struct fat_file fat;
	} inode;
};

static struct vol sys, other;
static struct squashfs squash;
static uint8_t pool[POOL_SIZE] __attribute__((aligned(64)));
static uint32_t used;
static unsigned nfiles;

static struct {
	char name[48];
	uint32_t off, size;
} files[MAX_FILES];

static const char *sys_part(void)
{
	return board->firmware_part ? board->firmware_part : "system";
}

static int vol_open(struct vol *v, const char *part, bool squash_ok)
{
	if (v->kind != V_CLOSED && !strcmp(v->part, part))
		return 0;
	v->kind = V_CLOSED;
	v->last[0] = 0;
	uint32_t first, count;
	int ret, f = 0, s = 0;
	if ((!emmc_get_card()->ready && (ret = emmc_init(true))) ||
	    (!emmc_part_get_count() && (ret = emmc_part_scan())) ||
	    (ret = emmc_part_find(part, &first, &count)))
		return ret;
	if (!(ret = ext4_open_lba(&v->fs.ext4, part, first, count)))
		v->kind = V_EXT4;
	else if (squash_ok && !(s = squashfs_open_lba(&squash, part, first, count)))
		v->kind = V_SQUASH;
	else if (!(f = fat_open_lba(&v->fs.fat, part, first, count)))
		v->kind = V_FAT;
	else {
		if (squash_ok)
			log_printf("firmware: %s: not ext4 (%d), squashfs (%d) or FAT (%d)\n", part,
				   ret, s, f);
		else
			log_printf("firmware: %s: not ext4 (%d) or FAT (%d)\n", part, ret, f);
		return ret;
	}
	v->part = part;
	return 0;
}

static int vol_lookup(struct vol *v, const char *path, uint64_t *size)
{
	int ret = 0;
	bool reg = false;
	if (strcmp(path, v->last)) {
		v->last[0] = 0;
		switch (v->kind) {
		case V_EXT4:
			ret = ext4_lookup(&v->fs.ext4, path, &v->inode.ext4);
			break;
		case V_SQUASH:
			ret = squashfs_lookup(&squash, path, &v->inode.squash);
			break;
		default:
			ret = fat_lookup(&v->fs.fat, path, &v->inode.fat);
			break;
		}
		if (ret)
			return ret;
		if (strlen(path) < sizeof v->last)
			strcpy(v->last, path);
	}
	switch (v->kind) {
	case V_EXT4:
		reg = (v->inode.ext4.mode & EXT4_S_IFMT) == EXT4_S_IFREG;
		*size = v->inode.ext4.size;
		break;
	case V_SQUASH:
		reg = (v->inode.squash.mode & SQUASHFS_S_IFMT) == SQUASHFS_S_IFREG;
		*size = v->inode.squash.size;
		break;
	default:
		reg = !(v->inode.fat.attr & FAT_ATTR_DIR);
		*size = v->inode.fat.size;
		break;
	}
	return reg ? 0 : -EINVAL;
}

static int vol_read(struct vol *v, const char *path, uint32_t off, void *buf, uint32_t len)
{
	uint64_t size;
	int ret = vol_lookup(v, path, &size);
	if (ret)
		return ret;
	switch (v->kind) {
	case V_EXT4:
		return ext4_read(&v->fs.ext4, &v->inode.ext4, off, buf, len);
	case V_SQUASH:
		return squashfs_read(&squash, &v->inode.squash, off, buf, len);
	default:
		return fat_read(&v->fs.fat, &v->inode.fat, off, buf, len);
	}
}

int firmware_read_from(const char *part, const char *path, uint32_t off, void *buf, uint32_t len)
{
	bool own = !part || !strcmp(part, sys_part());
	struct vol *v = own ? &sys : &other;
	int ret = vol_open(v, own ? sys_part() : part, own);
	return ret ? ret : vol_read(v, path, off, buf, len);
}

int firmware_read(const char *path, uint32_t off, void *buf, uint32_t len)
{
	return firmware_read_from(NULL, path, off, buf, len);
}

const void *firmware_get(const char *name, uint32_t *size)
{
	for (unsigned i = 0; i < nfiles; i++)
		if (!strcmp(files[i].name, name)) {
			*size = files[i].size;
			return pool + files[i].off;
		}
	char path[64];
	size_t len = strlen(name);
	uint64_t got = 0;
	int ret;
	if (nfiles == MAX_FILES || len >= sizeof files[0].name)
		return NULL;
	if ((ret = vol_open(&sys, sys_part(), true))) {
		log_printf("firmware: system partition: %d\n", ret);
		return NULL;
	}
	for (unsigned i = 0;; i++) {
		const char *dir = board->firmware_dirs[i];
		if (!dir) {
			log_printf("firmware: %s: %d\n", name, ret);
			return NULL;
		}
		size_t dlen = strlen(dir);
		if (dlen + len >= sizeof path)
			continue;
		memcpy(path, dir, dlen);
		memcpy(path + dlen, name, len + 1);
		if (!(ret = vol_lookup(&sys, path, &got)))
			break;
	}
	if (got > POOL_SIZE - used ||
	    vol_read(&sys, path, 0, pool + used, (uint32_t)got) != (int)got) {
		log_printf("firmware: %s: %lu bytes not read\n", path, (unsigned long)got);
		return NULL;
	}
	memcpy(files[nfiles].name, name, len + 1);
	files[nfiles].off = used;
	files[nfiles].size = *size = (uint32_t)got;
	used = (used + (uint32_t)got + 63) & ~63u;
	return pool + files[nfiles++].off;
}

/* A small file on another partition, such as a value written at the
 * factory; its length, or < 0. */
int storage_read_file(const char *part, const char *path, void *buf, uint32_t len)
{
	return firmware_read_from(part, path, 0, buf, len);
}
