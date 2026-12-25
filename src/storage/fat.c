#include <string.h>
#include "asteroid.h"
#include "emmc.h"
#include "fat.h"

#define ATTR_VOLUME 0x08u
#define ATTR_LFN    0x0fu
#define LFN_MAX     20u
#define DIRENT      32u

enum {
	FE_IO = -300,
	FE_RANGE,
	FE_MAGIC,
	FE_SECTOR,
	FE_GEOMETRY,
	FE_FAT12,
	FE_NOENT,
	FE_NOTDIR,
	FE_ISDIR,
	FE_CHAIN,
	FE_LOOP,
};

const char *fat_strerror(int err)
{
	switch (err) {
	case FE_IO:
		return "eMMC read failed";
	case FE_RANGE:
		return "outside the volume";
	case FE_MAGIC:
		return "no FAT boot sector";
	case FE_SECTOR:
		return "unsupported sector or cluster size";
	case FE_GEOMETRY:
		return "inconsistent boot sector";
	case FE_FAT12:
		return "FAT12 not supported";
	case FE_NOENT:
		return "no such file or directory";
	case FE_NOTDIR:
		return "not a directory";
	case FE_ISDIR:
		return "is a directory";
	case FE_CHAIN:
		return "corrupt cluster chain";
	case FE_LOOP:
		return "cluster chain loops";
	default:
		return err ? "error" : "ok";
	}
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool pow2(uint32_t v)
{
	return v && !(v & (v - 1));
}

static uint8_t lc(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 'a' - 'A') : c;
}

static int rd(struct fat *fs, uint32_t lba, uint32_t n, void *buf)
{
	if (lba > fs->sectors || n > fs->sectors - lba)
		return FE_RANGE;
	return emmc_read(fs->first_lba + lba, n, buf) ? FE_IO : 0;
}

static int cached(struct fat *fs, uint32_t lba, uint32_t n, const uint8_t **p)
{
	if (!fs->buf_count || lba < fs->buf_lba || lba + n > fs->buf_lba + fs->buf_count) {
		fs->buf_count = 0;
		int ret = rd(fs, lba, n, fs->buf);
		if (ret)
			return ret;
		fs->buf_lba = lba;
		fs->buf_count = n;
	}
	*p = fs->buf + (lba - fs->buf_lba) * EMMC_BLOCK;
	return 0;
}

static bool is_eoc(const struct fat *fs, uint32_t v)
{
	return v >= (fs->bits == 16 ? 0xfff8u : 0x0ffffff8u);
}

static bool valid(const struct fat *fs, uint32_t c)
{
	return c >= 2 && c - 2 < fs->clusters;
}

static uint32_t cluster_lba(const struct fat *fs, uint32_t c)
{
	return fs->data_lba + (c - 2) * (fs->cluster_bytes / EMMC_BLOCK);
}

static int next(struct fat *fs, uint32_t c, uint32_t *out)
{
	uint32_t off = c * (fs->bits / 8u), lba = fs->fat_lba + off / EMMC_BLOCK;
	if (fs->fat_cached != lba + 1) {
		fs->fat_cached = 0;
		int ret = rd(fs, lba, 1, fs->fatblk);
		if (ret)
			return ret;
		fs->fat_cached = lba + 1;
	}
	const uint8_t *p = fs->fatblk + off % EMMC_BLOCK;
	*out = fs->bits == 16 ? le16(p) : le32(p) & 0x0fffffffu;
	return 0;
}

int fat_open_lba(struct fat *fs, const char *name, uint32_t first_lba, uint32_t sectors)
{
	memset(fs, 0, sizeof *fs);
	fs->name = name;
	fs->first_lba = first_lba;
	fs->sectors = sectors;
	const uint8_t *b;
	int ret = cached(fs, 0, 1, &b);
	if (ret)
		return ret;
	if (b[510] != 0x55 || b[511] != 0xaa || (b[0] != 0xeb && b[0] != 0xe9))
		return FE_MAGIC;
	uint32_t ss = le16(b + 11), spc = b[13], rsvd = le16(b + 14), nfats = b[16];
	uint32_t root_ent = le16(b + 17), tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);
	uint32_t fatsz = le16(b + 22), active = 0;
	if (!pow2(ss) || ss < 512 || ss > FAT_BUF || !pow2(spc) || ss * spc > 65536)
		return FE_SECTOR;
	if (!rsvd || !nfats || !tot)
		return FE_GEOMETRY;
	if (fatsz) {
		fs->bits = 16;
		if (!root_ent)
			return FE_GEOMETRY;
	} else {
		fs->bits = 32;
		fatsz = le32(b + 36);
		uint16_t ext = le16(b + 40);
		if (root_ent || !fatsz || le16(b + 42))
			return FE_GEOMETRY;
		if (ext & 0x80)
			active = ext & 0xfu;
		if (active >= nfats)
			return FE_GEOMETRY;
		fs->root_cluster = le32(b + 44);
	}
	uint64_t root_start = rsvd + (uint64_t)nfats * fatsz;
	uint32_t root_secs = (root_ent * DIRENT + ss - 1) / ss;
	uint64_t data_start = root_start + root_secs;
	uint32_t k = ss / EMMC_BLOCK;
	if (data_start >= tot || (uint64_t)tot * k > sectors)
		return FE_GEOMETRY;
	fs->clusters = (uint32_t)((tot - data_start) / spc);
	if (fs->bits == 16 && fs->clusters < 4085)
		return FE_FAT12;
	if (fs->bits == 16 ? fs->clusters >= 65525 : fs->clusters >= 0x0ffffff5u - 2)
		return FE_GEOMETRY;
	if ((uint64_t)fatsz * ss < ((uint64_t)fs->clusters + 2) * (fs->bits / 8u))
		return FE_GEOMETRY;
	if (fs->bits == 32 && !valid(fs, fs->root_cluster))
		return FE_GEOMETRY;
	fs->sector_size = ss;
	fs->cluster_bytes = ss * spc;
	fs->fat_lba = (rsvd + active * fatsz) * k;
	fs->root_lba = (uint32_t)root_start * k;
	fs->root_blocks = root_secs * k;
	fs->data_lba = (uint32_t)data_start * k;
	return 0;
}

struct lfn {
	int next;
	uint8_t sum;
	uint16_t name[LFN_MAX * 13];
};

static const uint8_t lfn_pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static void lfn_add(struct lfn *l, const uint8_t *d)
{
	unsigned seq = d[0] & 0x1fu;
	if (d[0] & 0x40) {
		if (!seq || seq > LFN_MAX) {
			l->next = -1;
			return;
		}
		l->sum = d[13];
		for (unsigned i = 0; i < LFN_MAX * 13; i++)
			l->name[i] = 0;
	} else if (l->next <= 0 || seq != (unsigned)l->next || d[13] != l->sum) {
		l->next = -1;
		return;
	}
	for (unsigned i = 0; i < 13; i++)
		l->name[(seq - 1) * 13 + i] = le16(d + lfn_pos[i]);
	l->next = (int)seq - 1;
}

static uint8_t short_sum(const uint8_t *d)
{
	uint8_t sum = 0;
	for (unsigned i = 0; i < 11; i++)
		sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + d[i]);
	return sum;
}

static bool lfn_eq(const struct lfn *l, const char *name, unsigned n)
{
	if (n > LFN_MAX * 13 || (n < LFN_MAX * 13 && l->name[n]))
		return false;
	for (unsigned i = 0; i < n; i++)
		if (l->name[i] > 0x7f || lc((uint8_t)l->name[i]) != lc((uint8_t)name[i]))
			return false;
	return true;
}

static bool short_eq(const uint8_t *d, const char *name, unsigned n)
{
	char s[13];
	unsigned len = 0, base = 8, ext = 3;
	while (base && d[base - 1] == ' ')
		base--;
	while (ext && d[8 + ext - 1] == ' ')
		ext--;
	for (unsigned i = 0; i < base; i++)
		s[len++] = (char)(!i && d[0] == 0x05 ? 0xe5 : d[i]);
	if (ext)
		s[len++] = '.';
	for (unsigned i = 0; i < ext; i++)
		s[len++] = (char)d[8 + i];
	if (len != n)
		return false;
	for (unsigned i = 0; i < n; i++)
		if (lc((uint8_t)s[i]) != lc((uint8_t)name[i]))
			return false;
	return true;
}

/* 0 when the entry is the one named, 1 to go on, FE_NOENT at the end. */
static int entry(const struct fat *fs, const uint8_t *d, const char *name, unsigned n,
		 struct lfn *l, struct fat_file *out)
{
	if (!d[0])
		return FE_NOENT;
	if (d[0] == 0xe5) {
		l->next = -1;
		return 1;
	}
	if ((d[11] & 0x3fu) == ATTR_LFN) {
		lfn_add(l, d);
		return 1;
	}
	bool match = !l->next && l->sum == short_sum(d) && lfn_eq(l, name, n);
	l->next = -1;
	if (d[11] & ATTR_VOLUME)
		return 1;
	if (!match && !short_eq(d, name, n))
		return 1;
	out->attr = d[11];
	out->cluster = le16(d + 26) | (fs->bits == 32 ? (uint32_t)le16(d + 20) << 16 : 0);
	out->size = (d[11] & FAT_ATTR_DIR) ? 0 : le32(d + 28);
	return 0;
}

/* The root directory is cluster 0, as ".." entries name it. */
static int find(struct fat *fs, uint32_t dir, const char *name, unsigned n, struct fat_file *out)
{
	struct lfn l = { .next = -1 };
	bool fixed = !dir && fs->bits == 16;
	uint32_t c = dir ? dir : fs->root_cluster;
	for (uint32_t steps = 0;; steps++) {
		uint32_t lba, blocks;
		if (fixed) {
			lba = fs->root_lba;
			blocks = fs->root_blocks;
		} else {
			if (!valid(fs, c))
				return FE_CHAIN;
			lba = cluster_lba(fs, c);
			blocks = fs->cluster_bytes / EMMC_BLOCK;
		}
		for (uint32_t b = 0; b < blocks; b++) {
			const uint8_t *blk;
			int ret = cached(fs, lba + b, 1, &blk);
			if (ret)
				return ret;
			for (unsigned i = 0; i < EMMC_BLOCK; i += DIRENT)
				if ((ret = entry(fs, blk + i, name, n, &l, out)) != 1)
					return ret;
		}
		if (fixed)
			return FE_NOENT;
		if (steps >= fs->clusters)
			return FE_LOOP;
		int ret = next(fs, c, &c);
		if (ret)
			return ret;
		if (is_eoc(fs, c))
			return FE_NOENT;
	}
}

int fat_lookup(struct fat *fs, const char *path, struct fat_file *f)
{
	struct fat_file cur = { .attr = FAT_ATTR_DIR };
	for (;;) {
		while (*path == '/')
			path++;
		if (!*path)
			break;
		const char *e = path;
		while (*e && *e != '/')
			e++;
		unsigned n = (unsigned)(e - path);
		if (!(cur.attr & FAT_ATTR_DIR))
			return FE_NOTDIR;
		if (n != 1 || *path != '.') {
			int ret = find(fs, cur.cluster, path, n, &cur);
			if (ret)
				return ret;
		}
		path = e;
	}
	*f = cur;
	return 0;
}

static int seek(struct fat *fs, uint32_t start, uint32_t index, uint32_t *cluster)
{
	if (!valid(fs, start))
		return FE_CHAIN;
	uint32_t c = start, i = 0;
	if (fs->pos.start == start && fs->pos.index <= index) {
		c = fs->pos.cluster;
		i = fs->pos.index;
	}
	for (; i < index; i++) {
		int ret = next(fs, c, &c);
		if (ret)
			return ret;
		if (!valid(fs, c))
			return FE_CHAIN;
	}
	fs->pos.start = start;
	fs->pos.index = index;
	fs->pos.cluster = *cluster = c;
	return 0;
}

int fat_read(struct fat *fs, const struct fat_file *f, uint64_t off, void *buf, uint32_t len)
{
	uint8_t *out = buf;
	uint32_t cb = fs->cluster_bytes;
	if (f->attr & FAT_ATTR_DIR)
		return FE_ISDIR;
	if (off >= f->size)
		return 0;
	if (len > f->size - off)
		len = (uint32_t)(f->size - off);
	if (f->size > (uint64_t)fs->clusters * cb)
		return FE_CHAIN;
	uint32_t done = 0, c = 0;
	while (done < len) {
		uint32_t p = (uint32_t)off + done, within = p % cb;
		int ret = seek(fs, f->cluster, p / cb, &c);
		if (ret)
			return ret;
		uint32_t chunk = within & ~(FAT_BUF - 1);
		uint32_t n = (cb - chunk < FAT_BUF ? cb - chunk : FAT_BUF) / EMMC_BLOCK;
		const uint8_t *src;
		if ((ret = cached(fs, cluster_lba(fs, c) + chunk / EMMC_BLOCK, n, &src)))
			return ret;
		uint32_t k = chunk + n * EMMC_BLOCK - within;
		if (k > len - done)
			k = len - done;
		memcpy(out + done, src + (within - chunk), k);
		done += k;
	}
	if (off + len == f->size) {
		int ret = next(fs, c, &c);
		if (ret)
			return ret;
		if (!is_eoc(fs, c))
			return FE_CHAIN;
	}
	return (int)done;
}
