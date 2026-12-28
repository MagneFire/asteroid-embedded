#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "storage/firmware.c"
#include "storage/firmware.h"
#include "check.h"

enum fake_kind {
	F_NONE,
	F_EXT4,
	F_SQUASH,
	F_FAT
};

static const struct {
	const char *part, *path, *data;
	enum fake_kind kind;
} fake[] = {
	{ "system", "/etc/firmware/a330_pm4.fw", "pm4", F_SQUASH },
	{ "system", "/etc/firmware/wcnss.mdt", "mdt", F_SQUASH },
	{ "modem", "/image/wcnss.b00", "b00 on fat", F_FAT },
	{ "vendor", "/firmware/nv.bin", "nv on ext4", F_EXT4 },
	{ "persist", "/sensors/sns.reg", "reg", F_EXT4 },
	{ "fwfat", "/fw/pfp.fw", "pfp on fat", F_FAT },
	{ "junk", NULL, NULL, F_NONE },
};

static const char *const dirs[] = { "/vendor/firmware/", "/etc/firmware/", NULL };
static const struct board squash_board = { .firmware_dirs = dirs };
static const struct board fat_board = { .firmware_dirs = (const char *const[]){ "/fw/", NULL },
					.firmware_part = "fwfat" };
const struct board *board = &squash_board;

static struct emmc_info card = { .ready = true };
static unsigned ext4_opens, squash_opens, fat_opens, lookups;
static char logged[160];

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(logged, sizeof logged, fmt, ap);
	va_end(ap);
}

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
	return 7;
}

int emmc_part_scan(void)
{
	return 0;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	for (unsigned i = 0; i < ARRAY_SIZE(fake); i++)
		if (!strcmp(fake[i].part, name)) {
			*first = i;
			*count = 1;
			return 0;
		}
	return -2;
}

static int open_as(enum fake_kind kind, const char *name, uint32_t first)
{
	return fake[first].kind == kind ? 0 : -(int)kind - 10;
}

static int find(const char *part, enum fake_kind kind, const char *path, uint32_t *i)
{
	lookups++;
	for (*i = 0; *i < ARRAY_SIZE(fake); (*i)++)
		if (fake[*i].kind == kind && !strcmp(fake[*i].part, part) && fake[*i].path &&
		    !strcmp(fake[*i].path, path))
			return 0;
	return -2;
}

static int copy(uint32_t i, uint64_t off, void *buf, uint32_t len)
{
	uint32_t size = (uint32_t)strlen(fake[i].data);
	if (off >= size)
		return 0;
	if (len > size - off)
		len = size - (uint32_t)off;
	memcpy(buf, fake[i].data + off, len);
	return (int)len;
}

int ext4_open_lba(struct ext4 *fs, const char *name, uint32_t first_lba, uint32_t sectors)
{
	ext4_opens++;
	fs->name = name;
	return open_as(F_EXT4, name, first_lba);
}

int ext4_lookup(struct ext4 *fs, const char *path, struct ext4_inode *in)
{
	int r = find(fs->name, F_EXT4, path, &in->ino);
	in->mode = EXT4_S_IFREG;
	in->size = r ? 0 : strlen(fake[in->ino].data);
	return r;
}

int ext4_read(struct ext4 *fs, const struct ext4_inode *in, uint64_t off, void *buf, uint32_t len)
{
	return copy(in->ino, off, buf, len);
}

int squashfs_open_lba(struct squashfs *fs, const char *name, uint32_t first_lba, uint32_t sectors)
{
	squash_opens++;
	fs->name = name;
	return open_as(F_SQUASH, name, first_lba);
}

int squashfs_lookup(struct squashfs *fs, const char *path, struct squashfs_inode *in)
{
	int r = find(fs->name, F_SQUASH, path, &in->ino);
	in->mode = SQUASHFS_S_IFREG;
	in->size = r ? 0 : strlen(fake[in->ino].data);
	return r;
}

int squashfs_read(struct squashfs *fs, const struct squashfs_inode *in, uint64_t off, void *buf,
		  uint32_t len)
{
	return copy(in->ino, off, buf, len);
}

int fat_open_lba(struct fat *fs, const char *name, uint32_t first_lba, uint32_t sectors)
{
	fat_opens++;
	fs->name = name;
	return open_as(F_FAT, name, first_lba);
}

int fat_lookup(struct fat *fs, const char *path, struct fat_file *f)
{
	int r = find(fs->name, F_FAT, path, &f->cluster);
	f->attr = 0;
	f->size = r ? 0 : (uint32_t)strlen(fake[f->cluster].data);
	return r;
}

int fat_read(struct fat *fs, const struct fat_file *f, uint64_t off, void *buf, uint32_t len)
{
	return copy(f->cluster, off, buf, len);
}

static bool read_is(const char *part, const char *path, uint32_t off, const char *want)
{
	char buf[32] = { 0 };
	int n = firmware_read_from(part, path, off, buf, sizeof buf - 1);
	return n == (int)strlen(want) && !strcmp(buf, want);
}

static void opens(unsigned *e, unsigned *s, unsigned *f)
{
	*e = ext4_opens;
	*s = squash_opens;
	*f = fat_opens;
}

int main(void)
{
	unsigned e, s, f;

	CHECK(read_is(NULL, "/etc/firmware/a330_pm4.fw", 0, "pm4"));
	CHECK(ext4_opens == 1 && squash_opens == 1 && fat_opens == 0);
	CHECK(read_is("system", "/etc/firmware/wcnss.mdt", 1, "dt"));
	CHECK(squash_opens == 1);

	CHECK(read_is("modem", "/image/wcnss.b00", 0, "b00 on fat"));
	CHECK(ext4_opens == 2 && squash_opens == 1 && fat_opens == 1);

	unsigned l = lookups;
	CHECK(read_is("modem", "/image/wcnss.b00", 4, "on fat"));
	CHECK(fat_opens == 1 && lookups == l);

	CHECK(read_is("vendor", "/firmware/nv.bin", 0, "nv on ext4"));
	CHECK(ext4_opens == 3 && fat_opens == 1);
	CHECK(read_is(NULL, "/etc/firmware/a330_pm4.fw", 0, "pm4"));
	CHECK(squash_opens == 1);
	CHECK(storage_read_file("persist", "/sensors/sns.reg", (char[8]){ 0 }, 7) == 3);
	CHECK(ext4_opens == 4);
	opens(&e, &s, &f);
	CHECK(read_is("modem", "/image/wcnss.b00", 0, "b00 on fat"));
	CHECK(ext4_opens == e + 1 && squash_opens == s && fat_opens == f + 1);

	char buf[8];
	CHECK(firmware_read_from("modem", "/image/none", 0, buf, sizeof buf) < 0);
	CHECK(firmware_read_from("nothing", "/x", 0, buf, sizeof buf) == -2);
	CHECK(firmware_read_from("junk", "/x", 0, buf, sizeof buf) < 0);
	CHECK(!strcmp(logged, "firmware: junk: not ext4 (-11) or FAT (-13)\n"));
	CHECK(read_is("modem", "/image/wcnss.b00", 0, "b00 on fat"));

	uint32_t size;
	const char *p = firmware_get("wcnss.mdt", &size);
	CHECK(p && size == 3 && !memcmp(p, "mdt", 3));
	CHECK(firmware_get("wcnss.mdt", &size) == p);
	CHECK(!firmware_get("none.fw", &size));

	board = &fat_board;
	opens(&e, &s, &f);
	p = firmware_get("pfp.fw", &size);
	CHECK(p && size == 10 && !memcmp(p, "pfp on fat", 10));
	CHECK(ext4_opens == e + 1 && squash_opens == s + 1 && fat_opens == f + 1);

	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
