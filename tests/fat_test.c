#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#define reboot host_reboot
#include <unistd.h>
#undef reboot
#include "asteroid.h"
#include "storage/emmc.h"
#include "storage/fat.h"
#include "check.h"

static uint32_t rng = 1;

static uint32_t rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

#define PART_LBA 8u
static uint8_t *disk;
static int disk_fd = -1;
static uint64_t disk_bytes;

int emmc_read(uint32_t lba, uint32_t n, void *buf)
{
	uint64_t off = (uint64_t)lba * EMMC_BLOCK, len = (uint64_t)n * EMMC_BLOCK;
	if (off > disk_bytes || len > disk_bytes - off)
		return -1;
	if (disk) {
		memcpy(buf, disk + off, len);
		return 0;
	}
	return pread(disk_fd, buf, len, (off_t)off) == (ssize_t)len ? 0 : -1;
}

struct mk {
	uint8_t *v;
	unsigned bits;
	uint32_t ss, spc, cb, rsvd, nfats, fatsz, root_ent, tot, clusters, root_cluster;
	uint32_t data_start, root_start, next;
};

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, v);
	put16(p + 2, v >> 16);
}

static void set_fat(struct mk *m, uint32_t c, uint32_t v)
{
	for (uint32_t f = 0; f < m->nfats; f++) {
		uint8_t *p = m->v + (m->rsvd + f * m->fatsz) * m->ss;
		if (m->bits == 16)
			put16(p + c * 2, v);
		else
			put32(p + c * 4, v);
	}
}

static uint32_t get_fat(const struct mk *m, uint32_t c)
{
	const uint8_t *p = m->v + m->rsvd * m->ss;
	return m->bits == 16 ? (uint32_t)(p[c * 2] | p[c * 2 + 1] << 8) :
			       (uint32_t)(p[c * 4] | p[c * 4 + 1] << 8 | p[c * 4 + 2] << 16 |
					  (uint32_t)p[c * 4 + 3] << 24);
}

static uint32_t eoc(const struct mk *m)
{
	return m->bits == 16 ? 0xffffu : 0x0fffffffu;
}

static uint8_t *cluster(const struct mk *m, uint32_t c)
{
	return m->v + (m->data_start + (c - 2) * m->spc) * m->ss;
}

static void mk_init(struct mk *m, unsigned bits, uint32_t ss, uint32_t spc, uint32_t tot)
{
	memset(m, 0, sizeof *m);
	free(disk);
	disk_bytes = PART_LBA * EMMC_BLOCK + (uint64_t)tot * ss;
	disk = calloc(1, disk_bytes);
	memset(disk, 0x5a, PART_LBA * EMMC_BLOCK);
	m->v = disk + PART_LBA * EMMC_BLOCK;
	m->bits = bits;
	m->ss = ss;
	m->spc = spc;
	m->cb = ss * spc;
	m->tot = tot;
	m->nfats = 2;
	m->rsvd = bits == 16 ? 1 : 32;
	m->root_ent = bits == 16 ? 512 : 0;
	uint32_t root_secs = (m->root_ent * 32 + ss - 1) / ss;
	m->fatsz = (tot / spc + 2) * (bits / 8) / ss + 1;
	m->root_start = m->rsvd + m->nfats * m->fatsz;
	m->data_start = m->root_start + root_secs;
	m->clusters = (tot - m->data_start) / spc;
	uint8_t *b = m->v;
	b[0] = 0xeb;
	b[1] = 0x3c;
	b[2] = 0x90;
	memcpy(b + 3, "MSDOS5.0", 8);
	put16(b + 11, ss);
	b[13] = (uint8_t)spc;
	put16(b + 14, m->rsvd);
	b[16] = (uint8_t)m->nfats;
	put16(b + 17, m->root_ent);
	if (tot < 65536)
		put16(b + 19, tot);
	else
		put32(b + 32, tot);
	b[21] = 0xf8;
	if (bits == 16) {
		put16(b + 22, m->fatsz);
	} else {
		put32(b + 36, m->fatsz);
		put32(b + 44, 2);
		m->root_cluster = 2;
	}
	b[510] = 0x55;
	b[511] = 0xaa;
	set_fat(m, 0, 0xfffffff8u & eoc(m));
	set_fat(m, 1, eoc(m));
	m->next = 2;
	if (bits == 32) {
		set_fat(m, 2, eoc(m));
		m->next = 3;
	}
}

static uint32_t next_free(const struct mk *m, uint32_t c)
{
	while (get_fat(m, c))
		c++;
	return c;
}

static uint32_t alloc(struct mk *m, uint32_t n, uint32_t stride)
{
	if (!n)
		return 0;
	uint32_t first = next_free(m, m->next), c = first;
	set_fat(m, c, eoc(m));
	for (uint32_t i = 1; i < n; i++) {
		uint32_t nx = next_free(m, c + stride);
		set_fat(m, c, nx);
		set_fat(m, nx, eoc(m));
		c = nx;
	}
	return first;
}

static uint32_t write_file(struct mk *m, const uint8_t *data, uint32_t size, uint32_t stride)
{
	uint32_t n = (size + m->cb - 1) / m->cb, first = alloc(m, n, stride), c = first;
	for (uint32_t i = 0; i < n; i++) {
		uint32_t k = size - i * m->cb < m->cb ? size - i * m->cb : m->cb;
		memcpy(cluster(m, c), data + i * m->cb, k);
		c = get_fat(m, c);
	}
	return first;
}

struct dir {
	uint32_t first, used;
};

static uint8_t *slot(const struct mk *m, const struct dir *d, uint32_t i)
{
	uint32_t c = d->first ? d->first : m->root_cluster, per = m->cb / 32;
	if (!c)
		return m->v + m->root_start * m->ss + i * 32;
	for (; i >= per; i -= per)
		c = get_fat(m, c);
	return cluster(m, c) + i * 32;
}

static void short_name(uint8_t out[11], const char *name)
{
	memset(out, ' ', 11);
	const char *dot = strrchr(name, '.');
	if (!strcmp(name, ".") || !strcmp(name, ".."))
		dot = NULL;
	for (unsigned i = 0; name + i != dot && name[i] && i < 8; i++)
		out[i] = (uint8_t)name[i];
	for (unsigned i = 0; dot && dot[1 + i] && i < 3; i++)
		out[8 + i] = (uint8_t)dot[1 + i];
}

static uint8_t checksum(const uint8_t *s)
{
	uint8_t sum = 0;
	for (unsigned i = 0; i < 11; i++)
		sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + s[i]);
	return sum;
}

static const uint8_t lfn_pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static uint8_t *add(struct mk *m, struct dir *d, const char *lfn, const char *sname, uint8_t attr,
		    uint32_t first, uint32_t size)
{
	uint8_t s[11];
	short_name(s, sname);
	if (lfn) {
		unsigned len = (unsigned)strlen(lfn), n = (len + 12) / 13;
		for (unsigned k = n; k >= 1; k--) {
			uint8_t *e = slot(m, d, d->used++);
			memset(e, 0, 32);
			e[0] = (uint8_t)(k | (k == n ? 0x40 : 0));
			e[11] = 0x0f;
			e[13] = checksum(s);
			for (unsigned i = 0; i < 13; i++) {
				unsigned j = (k - 1) * 13 + i;
				put16(e + lfn_pos[i], j < len  ? (uint8_t)lfn[j] :
						      j == len ? 0 :
								 0xffff);
			}
		}
	}
	uint8_t *e = slot(m, d, d->used++);
	memset(e, 0, 32);
	memcpy(e, s, 11);
	e[11] = attr;
	put16(e + 26, first);
	put16(e + 20, first >> 16);
	put32(e + 28, size);
	return e;
}

static struct dir mkdir_in(struct mk *m, struct dir *parent, const char *lfn, const char *sname,
			   uint32_t clusters)
{
	struct dir d = { alloc(m, clusters, 1), 0 };
	for (uint32_t c = d.first; c < eoc(m) - 7; c = get_fat(m, c))
		memset(cluster(m, c), 0, m->cb);
	add(m, parent, lfn, sname, FAT_ATTR_DIR, d.first, 0);
	add(m, &d, NULL, ".", FAT_ATTR_DIR, d.first, 0);
	add(m, &d, NULL, "..", FAT_ATTR_DIR, parent->first, 0);
	return d;
}

static uint8_t *pattern(uint32_t size, uint32_t seed)
{
	uint8_t *p = malloc(size ? size : 1);
	for (uint32_t i = 0; i < size; i++) {
		seed = seed * 1103515245u + 12345u;
		p[i] = (uint8_t)(seed >> 16);
	}
	return p;
}

static struct fat fs;

static int open_vol(const struct mk *m)
{
	return fat_open_lba(&fs, "test", PART_LBA, (uint32_t)(disk_bytes / EMMC_BLOCK) - PART_LBA);
}

static void check_file(const char *path, const uint8_t *want, uint32_t size)
{
	struct fat_file f;
	int r = fat_lookup(&fs, path, &f);
	CHECK(!r);
	if (r) {
		fprintf(stderr, "  %s: %s\n", path, fat_strerror(r));
		return;
	}
	CHECK(f.size == size);
	uint8_t *got = malloc(size + 16);
	CHECK(fat_read(&fs, &f, 0, got, size + 16) == (int)size);
	CHECK(!memcmp(got, want, size));
	for (int i = 0; i < 40 && size; i++) {
		uint32_t off = rnd() % size, len = rnd() % (size - off + 1);
		memset(got, 0, size);
		CHECK(fat_read(&fs, &f, off, got, len) == (int)len);
		CHECK(!memcmp(got, want + off, len));
	}
	CHECK(fat_read(&fs, &f, size, got, 4) == 0);
	free(got);
}

static void check_missing(const char *path)
{
	struct fat_file f;
	CHECK(fat_lookup(&fs, path, &f) < 0);
}

static void test_volume(unsigned bits, uint32_t ss, uint32_t spc, uint32_t tot)
{
	struct mk m;
	mk_init(&m, bits, ss, spc, tot);
	struct dir root = { 0, 0 };
	add(&m, &root, NULL, "MODEM", 0x08, 0, 0);
	uint32_t small_size = 37, mdt_size = 924, big_size = 7 * m.cb + 123, nv_size = 2 * m.cb;
	uint8_t *small = pattern(small_size, 1), *mdt = pattern(mdt_size, 2);
	uint8_t *big = pattern(big_size, 3), *nv = pattern(nv_size, 4);
	add(&m, &root, NULL, "README.TXT", 0x20, write_file(&m, small, small_size, 1), small_size);
	if (m.clusters > 65600)
		m.next = 65600;
	struct dir image = mkdir_in(&m, &root, NULL, "IMAGE", 3);
	for (unsigned i = 0; i < m.cb / 32; i++) {
		char n[16];
		snprintf(n, sizeof n, "F%u.DAT", i);
		add(&m, &image, NULL, n, 0x20, 0, 0);
	}
	add(&m, &image, NULL, "WCNSS.B07", 0x20, 0, 5)[0] = 0xe5;
	add(&m, &image, NULL, "WCNSS.MDT", 0x20, write_file(&m, mdt, mdt_size, 1), mdt_size);
	add(&m, &image, NULL, "WCNSS.B06", 0x20, write_file(&m, big, big_size, 3), big_size);
	add(&m, &image, NULL, "EMPTY", 0x20, 0, 0);
	struct dir wlan = mkdir_in(&m, &image, "a directory with a long name", "ADIREC~1", 1);
	add(&m, &wlan, "WCNSS_qcom_wlan_nv.bin", "WCNSS_~1.BIN", 0x20,
	    write_file(&m, nv, nv_size, 2), nv_size);
	uint8_t *bad = add(&m, &wlan, "mismatched long name.txt", "MISMAT~1.TXT", 0x20, 0, 0);
	bad[0] = 'X';

	int r = open_vol(&m);
	CHECK(!r);
	if (r) {
		fprintf(stderr, "  FAT%u %u/%u: %s\n", bits, ss, spc, fat_strerror(r));
		goto out;
	}
	CHECK(fs.bits == bits && fs.cluster_bytes == m.cb && fs.clusters == m.clusters);
	check_file("/README.TXT", small, small_size);
	check_file("readme.txt", small, small_size);
	check_file("/image/wcnss.mdt", mdt, mdt_size);
	check_file("//IMAGE//Wcnss.Mdt", mdt, mdt_size);
	check_file("/./image/./wcnss.mdt", mdt, mdt_size);
	check_file("/image/../image/wcnss.mdt", mdt, mdt_size);
	check_file("/image/wcnss.b06", big, big_size);
	check_file("/image/empty", NULL, 0);
	check_file("/image/a directory with a long name/WCNSS_qcom_wlan_nv.bin", nv, nv_size);
	check_file("/IMAGE/A DIRECTORY WITH A LONG NAME/wcnss_qcom_wlan_nv.BIN", nv, nv_size);
	check_file("/image/adirec~1/wcnss_~1.bin", nv, nv_size);
	check_missing("/image/a directory with a long name/mismatched long name.txt");
	check_missing("/image/wcnss.b07");
	check_missing("/image/wcnss.b6");
	check_missing("/image/wcnss.mdt.");
	check_missing("/modem");
	check_missing("/nothing/wcnss.mdt");
	check_missing("/readme.txt/x");
	check_missing("/image/a directory with a long name/WCNSS_qcom_wlan_nv.bin.x");
	check_missing("/image/a directory with a long nam");

	struct fat_file f;
	uint8_t buf[16];
	CHECK(!fat_lookup(&fs, "/image", &f) && (f.attr & FAT_ATTR_DIR));
	CHECK(fat_read(&fs, &f, 0, buf, sizeof buf) < 0);
	CHECK(!fat_lookup(&fs, "/", &f) && (f.attr & FAT_ATTR_DIR));
out:
	free(small);
	free(mdt);
	free(big);
	free(nv);
}

static void test_chains(unsigned bits)
{
	struct mk m;
	mk_init(&m, bits, 512, 1, bits == 16 ? 4400 : 2000);
	struct dir root = { 0, 0 };
	uint32_t size = 3 * m.cb;
	uint8_t *data = pattern(size, 9);
	uint32_t loop = write_file(&m, data, size, 1);
	add(&m, &root, NULL, "LOOP", 0x20, loop, size);
	set_fat(&m, loop + 2, loop);
	uint32_t self = write_file(&m, data, size, 1);
	add(&m, &root, NULL, "SELF", 0x20, self, size);
	set_fat(&m, self + 1, self + 1);
	uint32_t free_c = write_file(&m, data, size, 1);
	add(&m, &root, NULL, "FREE", 0x20, free_c, size);
	set_fat(&m, free_c, m.clusters);
	uint32_t range = write_file(&m, data, size, 1);
	add(&m, &root, NULL, "RANGE", 0x20, range, size);
	set_fat(&m, range + 1, m.clusters + 2);
	uint32_t shorter = write_file(&m, data, size, 1);
	add(&m, &root, NULL, "SHORT", 0x20, shorter, size);
	set_fat(&m, shorter + 1, eoc(&m));
	add(&m, &root, NULL, "HUGE", 0x20, write_file(&m, data, size, 1), 0xfffffff0u);
	add(&m, &root, NULL, "NOSTART", 0x20, 0, size);
	add(&m, &root, NULL, "BADSTART", 0x20, m.clusters + 2, size);
	struct dir sub = mkdir_in(&m, &root, NULL, "SUB", 1);
	while (sub.used < m.cb / 32)
		add(&m, &sub, NULL, "PAD", 0x20, 0, 0);
	set_fat(&m, sub.first, sub.first);
	struct dir bad = mkdir_in(&m, &root, NULL, "BADDIR", 1);
	put16(slot(&m, &root, root.used - 1) + 26, 1);
	(void)bad;
	add(&m, &root, NULL, "OK", 0x20, write_file(&m, data, size, 1), size);
	if (bits == 32) {
		while (root.used < m.cb / 32)
			add(&m, &root, NULL, "PAD", 0x20, 0, 0);
		set_fat(&m, m.root_cluster, m.root_cluster);
	}

	CHECK(!open_vol(&m));
	uint8_t *got = malloc(size);
	const char *names[] = { "/LOOP",  "/SELF", "/FREE",    "/RANGE",
				"/SHORT", "/HUGE", "/NOSTART", "/BADSTART" };
	for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
		struct fat_file f;
		int r = fat_lookup(&fs, names[i], &f);
		CHECK(!r);
		if (r)
			continue;
		r = fat_read(&fs, &f, 0, got, size);
		if (r >= 0)
			fprintf(stderr, "  FAT%u %s read %d\n", bits, names[i], r);
		CHECK(r < 0);
	}
	struct fat_file f;
	CHECK(fat_lookup(&fs, "/SUB/x", &f) < 0);
	CHECK(fat_lookup(&fs, "/BADDIR/x", &f) < 0);
	if (bits == 32)
		CHECK(fat_lookup(&fs, "/nothing", &f) < 0);
	CHECK(!fat_lookup(&fs, "/OK", &f));
	CHECK(fat_read(&fs, &f, 0, got, size) == (int)size && !memcmp(got, data, size));
	free(got);
	free(data);
}

static void test_boot(void)
{
	struct mk m;

	struct {
		unsigned off, size;
		uint32_t value;
	} bad[] = {
		{ 510, 1, 0 },   { 0, 1, 0 },  { 11, 2, 256 }, { 11, 2, 8192 }, { 11, 2, 1000 },
		{ 13, 1, 3 },    { 13, 1, 0 }, { 14, 2, 0 },   { 16, 1, 0 },    { 17, 2, 0 },
		{ 19, 2, 9000 }, { 19, 2, 0 }, { 22, 2, 1 },   { 13, 1, 128 },
	};

	for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
		mk_init(&m, 16, 512, 1, 4400);
		if (bad[i].size == 1)
			m.v[bad[i].off] = (uint8_t)bad[i].value;
		else
			put16(m.v + bad[i].off, bad[i].value);
		int r = open_vol(&m);
		if (!r)
			fprintf(stderr, "  boot sector byte %u = %u accepted\n", bad[i].off,
				bad[i].value);
		CHECK(r < 0);
	}
	/* Too few clusters for FAT16 is FAT12. */
	mk_init(&m, 16, 512, 1, 2000);
	CHECK(open_vol(&m) < 0);
	mk_init(&m, 16, 512, 1, 4400);
	/* A volume larger than its partition: only what is outside is lost. */
	CHECK(fat_open_lba(&fs, "test", PART_LBA, 4399) == 0 && fs.clusters == m.clusters - 1);
	CHECK(fat_open_lba(&fs, "test", PART_LBA, m.data_start) < 0);
	CHECK(fat_open_lba(&fs, "test", PART_LBA, 4400) == 0);
	mk_init(&m, 32, 512, 1, 2000);
	put16(m.v + 17, 16);
	CHECK(open_vol(&m) < 0);
	mk_init(&m, 32, 512, 1, 2000);
	put32(m.v + 44, 1);
	CHECK(open_vol(&m) < 0);
	mk_init(&m, 32, 512, 1, 2000);
	put32(m.v + 36, 1);
	CHECK(open_vol(&m) < 0);
	mk_init(&m, 32, 512, 1, 2000);
	put16(m.v + 40, 0x80 | 5);
	CHECK(open_vol(&m) < 0);
	/* Mirroring off: the second FAT is the one in use. */
	mk_init(&m, 32, 512, 1, 2000);
	struct dir root = { 0, 0 };
	uint8_t *data = pattern(1500, 5);
	uint32_t first = write_file(&m, data, 1500, 1);
	add(&m, &root, NULL, "F", 0x20, first, 1500);
	put32(m.v + m.rsvd * m.ss + (first + 1) * 4, 0);
	put16(m.v + 40, 0x81);
	CHECK(!open_vol(&m));
	check_file("/f", data, 1500);
	free(data);

	mk_init(&m, 16, 512, 1, 4400);
	uint8_t *keep = malloc(disk_bytes);
	memcpy(keep, disk, disk_bytes);
	for (int i = 0; i < 3000; i++) {
		memcpy(disk, keep, disk_bytes);
		for (int k = 0; k < 4; k++) {
			uint32_t off = rnd() % ((m.data_start + 8) * m.ss);
			m.v[i & 1 ? off % 64 : off] = (uint8_t)rnd();
		}
		struct fat_file f;
		uint8_t buf[600];
		if (!open_vol(&m) && !fat_lookup(&fs, "/a/b", &f))
			CHECK(fat_read(&fs, &f, rnd() % 1000, buf, sizeof buf) <= (int)sizeof buf);
	}
	free(keep);
}

/* A 64 MiB volume of 4096-byte sectors in a partition of 1 MiB. */
static void test_oversized(void)
{
	struct mk volume;
	mk_init(&volume, 16, 4096, 4, 16384);
	struct dir root = { 0, 0 };
	struct dir image = mkdir_in(&volume, &root, NULL, "IMAGE", 1);
	uint32_t patch_size = 219956, nvm_size = 4913;
	uint8_t *patch = pattern(patch_size, 11), *nvm = pattern(nvm_size, 12);
	add(&volume, &image, NULL, "PATCH.TLV", 0x20, write_file(&volume, patch, patch_size, 1),
	    patch_size);
	add(&volume, &image, NULL, "NVM.BIN", 0x20, write_file(&volume, nvm, nvm_size, 1),
	    nvm_size);
	uint32_t partition = 2048, inside = (256 - volume.data_start) / 4;
	volume.next = 2 + inside - 1;
	uint32_t crossing = write_file(&volume, nvm, nvm_size, 1);
	add(&volume, &image, NULL, "EDGE.BIN", 0x20, crossing, nvm_size);
	uint32_t outside = write_file(&volume, nvm, nvm_size, 1);
	add(&volume, &image, NULL, "OUTSIDE.BIN", 0x20, outside, nvm_size);
	CHECK(crossing == 1 + inside && outside == 2 + inside);

	CHECK(!fat_open_lba(&fs, "test", PART_LBA, partition));
	CHECK(fs.bits == 16 && fs.sector_size == 4096 && fs.clusters == inside);
	check_file("image/patch.tlv", patch, patch_size);
	check_file("image/nvm.bin", nvm, nvm_size);
	check_file("image/edge.bin", nvm, nvm_size);
	struct fat_file file;
	uint8_t buf[16];
	CHECK(!fat_lookup(&fs, "image/outside.bin", &file));
	CHECK(fat_read(&fs, &file, 0, buf, sizeof buf) < 0);
	free(patch);
	free(nvm);
}

static void test_fuzz(void)
{
	for (int round = 0; round < 200; round++) {
		struct mk m;
		mk_init(&m, round & 1 ? 32 : 16, 512, 1, round & 1 ? 2000 : 4400);
		struct dir root = { 0, 0 };
		struct dir sub = mkdir_in(&m, &root, "sub directory", "SUBDIR~1", 2);
		uint8_t *data = pattern(5000, (uint32_t)round);
		for (int i = 0; i < 6; i++) {
			char n[16];
			snprintf(n, sizeof n, "FILE%d.BIN", i);
			add(&m, i & 1 ? &sub : &root, i & 2 ? "a long file name" : NULL, n, 0x20,
			    write_file(&m, data, 1000 * (uint32_t)i, 1 + (uint32_t)i % 3),
			    1000 * (uint32_t)i);
		}
		uint32_t span = (m.data_start + 40) * m.ss;
		for (int k = 0; k < 8; k++)
			m.v[m.rsvd * m.ss + rnd() % (span - m.rsvd * m.ss)] = (uint8_t)rnd();
		uint8_t buf[5000];
		if (!open_vol(&m))
			for (int i = 0; i < 6; i++) {
				char p[48];
				struct fat_file f;
				snprintf(p, sizeof p, "%sFILE%d.BIN",
					 i & 1 ? "/sub directory/" : "/", i);
				if (!fat_lookup(&fs, p, &f))
					CHECK(fat_read(&fs, &f, 0, buf, sizeof buf) <=
					      (int)sizeof buf);
			}
		free(data);
	}
}

static void test_real(const char *image, const char *dir, const char *inside)
{
	disk_fd = open(image, O_RDONLY);
	CHECK(disk_fd >= 0);
	if (disk_fd < 0)
		return;
	free(disk);
	disk = NULL;
	struct stat st;
	fstat(disk_fd, &st);
	disk_bytes = (uint64_t)st.st_size;
	int r = fat_open_lba(&fs, image, 0, (uint32_t)(disk_bytes / EMMC_BLOCK));
	CHECK(!r);
	DIR *d = opendir(dir);
	CHECK(d);
	unsigned files = 0;
	for (struct dirent *e; !r && d && (e = readdir(d));) {
		char host[512], path[512];
		snprintf(host, sizeof host, "%s/%s", dir, e->d_name);
		snprintf(path, sizeof path, "%s/%s", inside, e->d_name);
		if (stat(host, &st) || !S_ISREG(st.st_mode))
			continue;
		uint8_t *want = malloc((size_t)st.st_size + 1),
			*got = malloc((size_t)st.st_size + 1);
		int fd = open(host, O_RDONLY);
		CHECK(read(fd, want, (size_t)st.st_size) == st.st_size);
		close(fd);
		struct fat_file f;
		int n = -1;
		if (!(r = fat_lookup(&fs, path, &f)))
			n = fat_read(&fs, &f, 0, got, (uint32_t)st.st_size + 1);
		if (n != st.st_size || memcmp(got, want, (size_t)st.st_size)) {
			fprintf(stderr, "  %s: %d (%s)\n", path, n, fat_strerror(r ? r : n));
			failures++;
		}
		r = 0;
		files++;
		free(want);
		free(got);
	}
	if (d)
		closedir(d);
	printf("fat_test: %u files of %s compared\n", files, image);
	close(disk_fd);
	disk_fd = -1;
}

int main(int argc, char **argv)
{
	test_volume(16, 512, 1, 4400);
	test_volume(16, 512, 32, 131072);
	test_volume(16, 2048, 4, 20000);
	test_volume(16, 4096, 1, 4400);
	test_volume(32, 512, 1, 4000);
	test_volume(32, 4096, 2, 3000);
	/* Clusters past 65535 take the entries' high word. */
	test_volume(32, 512, 1, 70000);
	test_chains(16);
	test_chains(32);
	test_boot();
	test_oversized();
	test_fuzz();
	if (argc > 3)
		test_real(argv[1], argv[2], argv[3]);
	else
		printf("fat_test: no real image given, skipping it\n");
	free(disk);
	if (failures)
		return 1;
	printf("fat_test: ok\n");
	return 0;
}
