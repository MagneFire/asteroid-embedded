#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <mbedtls/sha1.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "check.h"
#include "lib/bytes.h"
#include "lib/crc32.h"
#include "storage/bootimg.h"
#include "storage/emmc.h"
#include "storage/emmc_host.h"
#include "storage/update.h"
#include "usb/adb.h"

#define SECTORS     8192u
#define BOOT_FIRST  2048u
#define BOOT_BLOCKS 1024u
#define CACHE_FIRST 4096u
/* Reaches past what the disk has of it. */
#define RINATO_FIRST  7168u
#define RINATO_BLOCKS 16384u
#define CARD_SECTORS  (RINATO_FIRST + RINATO_BLOCKS)
/* In the header's command line, so a garbled header still looks like an image. */
#define GARBLED_BYTE 100u
#define PLAIN_KERNEL (5 * BOOTIMG_PAGE - 100)

static const char *const names[] = { "boot", "cache", "recovery" };
static const char *const rinato_names[] = { "csa", "param", "recovery", "boot" };
static const char *const without_boot[] = { "csa", "param", "recovery", "BOOT" };
static const char *const twice[] = { "boot", "cache", "boot" };
static struct board smelt = { .name = "smelt",
			      .compatible = "moto,smelt",
			      .part_names = names,
			      .part_count = ARRAY_SIZE(names) };
const struct board *board = &smelt;
bool board_assumed;

static uint8_t disk[SECTORS * 512], ext_csd[512];
static unsigned writes, stray_writes;
static uint32_t target_first = BOOT_FIRST;
static unsigned garble, garble_after, fail_write;
/* One more write to garble, counted from 1. */
static unsigned garble_write;
static bool cache_off, refuse_flush, switch_error;
static unsigned flushes;
/* The write the power fails in, 0 for none, and whether that one still lands. */
static unsigned cut_write;
static bool cut_lands, unpowered;
/* What the card has outside of its cache, and what it took last. */
static uint8_t flushed[SECTORS * 512];
static uint32_t last_write, last_blocks;
static bool cable = true;
static uint32_t percent = 80;

uint32_t time_ms(void)
{
	static uint32_t t;
	return t++;
}

bool batt_has_cable(void)
{
	return cable;
}

uint32_t batt_get_percent(void)
{
	return percent;
}

static struct adb_file stage = { .name = ADB_STAGE_NAME };
static bool have_stage;
static const uint8_t *started;
static int start_result;
static char said[256];

struct adb_file *adb_fs_find(const char *name)
{
	return have_stage && !strcmp(name, stage.name) ? &stage : NULL;
}

bool adb_fs_pin(struct adb_file *file, bool pinned)
{
	file->pinned = pinned;
	return true;
}

bool console_parse_word(const char **pos, const char *word)
{
	size_t len = strlen(word);
	if (strncmp(*pos, word, len) || ((*pos)[len] && (*pos)[len] != ' '))
		return false;
	*pos += len + strspn(*pos + len, " ");
	return true;
}

int soc_ram_boot(const uint8_t *kernel)
{
	started = kernel;
	return start_result;
}

static void put32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

int emmc_host_init(struct emmc_info *card)
{
	card->clock_hz = 400000;
	memset(ext_csd, 0, sizeof ext_csd);
	put32(ext_csd + 212, CARD_SECTORS);
	ext_csd[33] = !cache_off;
	return 0;
}

int emmc_host_send(struct emmc_cmd *c)
{
	memset(c->resp, 0, sizeof c->resp);
	if (unpowered)
		return -1;
	c->resp[0] = 0x900;
	switch (c->index) {
	case 1:
		c->resp[0] = 0xc0ff8080;
		break;
	case 6:
		if ((c->arg >> 16 & 0xff) == 32) {
			flushes++;
			switch_error = refuse_flush;
			if (!refuse_flush)
				memcpy(flushed, disk, sizeof disk);
		}
		if (c->arg >> 24 == 3)
			ext_csd[c->arg >> 16 & 0xff] = (uint8_t)(c->arg >> 8);
		break;
	case 8:
		memcpy(emmc_bounce, ext_csd, 512);
		break;
	case 13:
		c->resp[0] |= switch_error ? BIT(7) : 0;
		switch_error = false;
		break;
	case 17:
	case 18:
		if (c->arg + c->blocks > SECTORS)
			return -1;
		memcpy(emmc_bounce, disk + c->arg * 512, c->blocks * 512);
		break;
	case 24:
	case 25:
		writes++;
		if (c->arg < target_first || c->arg + c->blocks > target_first + BOOT_BLOCKS)
			stray_writes++;
		if (fail_write && !--fail_write)
			return -1;
		last_write = c->arg;
		last_blocks = c->blocks;
		if (cut_write && !--cut_write) {
			unpowered = true;
			if (!cut_lands)
				last_blocks /= 2;
		}
		memcpy(disk + c->arg * 512, emmc_bounce, last_blocks * 512);
		if (cache_off)
			memcpy(flushed + c->arg * 512, emmc_bounce, last_blocks * 512);
		if (unpowered)
			return -1;
		if (garble && garble_after) {
			garble_after--;
		} else if (garble) {
			garble--;
			disk[c->arg * 512 + GARBLED_BYTE] ^= 1;
		}
		if (garble_write && !--garble_write)
			disk[c->arg * 512 + GARBLED_BYTE] ^= 1;
		break;
	}
	return 0;
}

int emmc_host_clock(uint32_t hz, uint32_t *actual)
{
	*actual = hz;
	return 0;
}

void emmc_host_open_drain(bool on)
{
}

void emmc_host_high_speed(void)
{
}

unsigned emmc_host_get_max_width(void)
{
	return 8;
}

void emmc_host_set_width(unsigned bits)
{
}

int emmc_host_rest(bool on)
{
	return 0;
}

static void entry_in(uint32_t sector, unsigned i, uint8_t type, uint32_t first, uint32_t count)
{
	uint8_t *table = disk + sector * 512, *fields = table + 446 + 16 * i;
	fields[4] = type;
	put32(fields + 8, first);
	put32(fields + 12, count);
	table[510] = 0x55;
	table[511] = 0xaa;
}

static void entry(unsigned i, uint32_t first, uint32_t count)
{
	entry_in(0, i, 0x83, first, count);
}

static void card_up(void)
{
	CHECK(!emmc_init(true) && !emmc_part_scan());
}

static uint8_t *load(const char *path, uint32_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		printf("update_test: %s does not open\n", path);
		exit(1);
	}
	fseek(f, 0, SEEK_END);
	*len = (uint32_t)ftell(f);
	rewind(f);
	uint8_t *img = malloc(*len + BOOTIMG_PAGE);
	if (fread(img, 1, *len, f) != *len)
		exit(1);
	fclose(f);
	memset(img + *len, 0, BOOTIMG_PAGE);
	return img;
}

/* Makes the id match again after a change. */
static void reseal(uint8_t *img)
{
	uint32_t at = BOOTIMG_PAGE;
	uint8_t id[20];
	const uint32_t size[] = { le32(img + 8), le32(img + 16), 0, le32(img + 40) };
	mbedtls_sha1_context sha;
	mbedtls_sha1_init(&sha);
	mbedtls_sha1_starts(&sha);
	for (unsigned i = 0; i < 4; i++) {
		mbedtls_sha1_update(&sha, img + at, size[i]);
		mbedtls_sha1_update(&sha, img + 8 + 8 * (i < 3 ? i : 4), 4);
		at += (size[i] + BOOTIMG_PAGE - 1) & ~(BOOTIMG_PAGE - 1);
	}
	mbedtls_sha1_finish(&sha, id);
	memcpy(img + 576, id, sizeof id);
}

static const struct bootimg_want want = {
	BOOT_KERNEL_ADDR, BOOT_RAMDISK_ADDR, BOOT_SECOND_ADDR, BOOT_TAGS_ADDR, 0, false, false
};

static bool refused(const uint8_t *img, uint32_t len, const struct bootimg_want *w, const char *why)
{
	struct bootimg b;
	const char *got = bootimg_check(img, len, w, &b);
	if (got && !strcmp(got, why))
		return true;
	printf("update_test: got %s, not %s\n", got ? got : "no refusal", why);
	return false;
}

static bool changed(const uint8_t *img, uint32_t len, uint32_t off, uint32_t v, bool sealed,
		    const char *why)
{
	uint8_t *copy = malloc(len);
	memcpy(copy, img, len);
	put32(copy + off, v);
	if (sealed)
		reseal(copy);
	bool r = refused(copy, len, &want, why);
	free(copy);
	return r;
}

static void test_image(uint8_t *img, uint32_t len)
{
	struct bootimg b;
	struct bootimg_want w = want;
	CHECK(!bootimg_check(img, len, &want, &b));
	CHECK(b.kernel == BOOTIMG_PAGE && b.end <= len && b.tree > b.kernel);
	uint32_t kernel = b.kernel, size = b.kernel_size, tree = b.tree;

	CHECK(changed(img, len, 0, 0, false, "not an Android boot image"));
	CHECK(refused(img, BOOTIMG_PAGE - 512, &want, "not an Android boot image"));
	CHECK(refused(img, len - 100, &want, "not a whole number of blocks"));
	CHECK(refused(img, b.end - BOOTIMG_PAGE, &want, "parts reach past the end"));
	CHECK(changed(img, len, 36, 4096, false, "page size is not 2048"));
	CHECK(changed(img, len, 24, 512, false, "has a second stage"));
	CHECK(changed(img, len, 12, 0x82008000, false, "load addresses are not this watch's"));
	CHECK(changed(img, len, 20, 0, false, "load addresses are not this watch's"));
	CHECK(changed(img, len, 28, 0x85f00000, false, "load addresses are not this watch's"));
	CHECK(changed(img, len, 32, 0, false, "load addresses are not this watch's"));
	CHECK(changed(img, len, 8, 0xfffff000, false, "parts reach past the end"));
	CHECK(changed(img, len, 40, len, false, "parts reach past the end"));
	CHECK(changed(img, len, 8, 16, true, "no kernel"));
	CHECK(changed(img, len, kernel + 0x100, 0x12345678, false, "checksum does not match"));
	CHECK(changed(img, len, b.dt + 4, 9, false, "checksum does not match"));
	CHECK(changed(img, len, kernel + 0x24, 0, true, "no device tree behind the kernel"));
	CHECK(changed(img, len, kernel + 0x2c, size, true, "no device tree behind the kernel"));
	CHECK(changed(img, len, kernel + 0x2c, 0x7ffffffc, true,
		      "no device tree behind the kernel"));
	CHECK(changed(img, len, tree, 0, true, "no device tree behind the kernel"));
	CHECK(changed(img, len, tree + 4, 0x00000100, true, "no device tree behind the kernel"));

	w.kernel_max = size - 1;
	CHECK(refused(img, len, &w, "kernel too large for the bootloader"));
	w.kernel_max = size;
	CHECK(!bootimg_check(img, len, &w, &b));
	w.zero_page = true;
	uint32_t end = b.end;
	CHECK(refused(img, end, &w, "no page of zeros at the end"));
	CHECK(!bootimg_check(img, end + BOOTIMG_PAGE, &w, &b));
	b.end = 3 * 4096 - BOOTIMG_PAGE;
	CHECK(bootimg_get_size(&b, &w) == 3 * 4096 && bootimg_get_size(&b, &want) == 3 * 4096);
	b.end = 3 * 4096;
	CHECK(bootimg_get_size(&b, &w) == 4 * 4096 && bootimg_get_size(&b, &want) == 3 * 4096);
	img[end + 5] = 1;
	CHECK(refused(img, end + BOOTIMG_PAGE, &w, "no page of zeros at the end"));
	img[end + 5] = 0;

	CHECK(!bootimg_check(img, len, &want, &b));
	CHECK(bootimg_has_tree(img, &b, BOOTIMG_APPENDED, "moto,smelt"));
	CHECK(!bootimg_has_tree(img, &b, BOOTIMG_FIRST, "moto,smelt"));
	CHECK(bootimg_has_tree(img, &b, BOOTIMG_FIRST, "mobvoi,catfish"));
	CHECK(bootimg_has_tree(img, &b, BOOTIMG_TABLE, "huawei,sturgeon"));
	CHECK(!bootimg_has_tree(img, &b, BOOTIMG_APPENDED, "huawei,sturgeon"));
	CHECK(!bootimg_has_tree(img, &b, BOOTIMG_APPENDED | BOOTIMG_TABLE, "bcm,java"));
	CHECK(!bootimg_has_tree(img, &b, BOOTIMG_APPENDED | BOOTIMG_TABLE, "moto"));
}

/* An image without trees, named only by a string in its kernel. */
static uint8_t *plain_image(const char *name, size_t name_len, uint32_t kernel_size, uint32_t *len)
{
	*len = BOOTIMG_PAGE + ((kernel_size + BOOTIMG_PAGE - 1) & ~(BOOTIMG_PAGE - 1));
	uint8_t *img = calloc(1, *len);
	memcpy(img, "ANDROID!", 8);
	put32(img + 8, kernel_size);
	put32(img + 12, BOOT_KERNEL_ADDR);
	put32(img + 20, BOOT_RAMDISK_ADDR);
	put32(img + 28, BOOT_SECOND_ADDR);
	put32(img + 32, BOOT_TAGS_ADDR);
	put32(img + 36, BOOTIMG_PAGE);
	memset(img + BOOTIMG_PAGE, 0x5a, kernel_size);
	memcpy(img + BOOTIMG_PAGE + kernel_size - name_len, name, name_len);
	reseal(img);
	return img;
}

static bool word_refused(const uint8_t *img, uint32_t len, uint32_t off, uint32_t value,
			 const struct bootimg_want *wanted, const char *why)
{
	uint8_t *copy = malloc(len);
	memcpy(copy, img, len);
	put32(copy + off, value);
	bool is_refused = refused(copy, len, wanted, why);
	free(copy);
	return is_refused;
}

static void test_plain_image(const uint8_t *with_tree, uint32_t with_tree_len)
{
	static const char name[] = "samsung,rinato";
	struct bootimg_want kernel_only = want;
	struct bootimg parts;
	uint32_t len;
	kernel_only.kernel_only = true;
	uint8_t *img = plain_image(name, sizeof name, PLAIN_KERNEL, &len);
	CHECK(refused(img, len, &want, "no device tree behind the kernel"));
	CHECK(!bootimg_check(img, len, &kernel_only, &parts) && !parts.tree);
	CHECK(!bootimg_has_tree(img, &parts, BOOTIMG_FIRST | BOOTIMG_APPENDED | BOOTIMG_TABLE,
				name));
	CHECK(bootimg_has_name(img, &parts, name));
	CHECK(!bootimg_has_name(img, &parts, "samsung,rinat"));
	CHECK(!bootimg_has_name(img, &parts, "samsung,other"));

	CHECK(word_refused(img, len, 8, 0, &kernel_only, "no kernel"));
	CHECK(word_refused(img, len, 16, 1, &kernel_only, "has more than a kernel"));
	CHECK(word_refused(img, len, 24, 1, &kernel_only, "has a second stage"));
	CHECK(word_refused(img, len, 40, 1, &kernel_only, "has more than a kernel"));
	CHECK(word_refused(img, len, 36, 8192, &kernel_only, "page size is not 2048"));
	kernel_only.kernel_max = parts.kernel_size;
	CHECK(!bootimg_check(img, len, &kernel_only, &parts));
	kernel_only.kernel_max--;
	CHECK(refused(img, len, &kernel_only, "kernel too large for the bootloader"));
	kernel_only.kernel_max = 0;
	kernel_only.kernel_addr ^= 0x10000000;
	CHECK(refused(img, len, &kernel_only, "load addresses are not this watch's"));
	kernel_only.kernel_addr = want.kernel_addr;
	img[2 * BOOTIMG_PAGE] ^= 1;
	CHECK(refused(img, len, &kernel_only, "checksum does not match"));
	free(img);

	img = plain_image(name, sizeof name - 1, PLAIN_KERNEL, &len);
	CHECK(!bootimg_check(img, len, &kernel_only, &parts) &&
	      !bootimg_has_name(img, &parts, name));
	free(img);

	CHECK(refused(with_tree, with_tree_len, &kernel_only, "has more than a kernel"));
	img = malloc(with_tree_len);
	memcpy(img, with_tree, with_tree_len);
	put32(img + 40, 0);
	reseal(img);
	CHECK(!bootimg_check(img, with_tree_len, &kernel_only, &parts) && parts.tree);
	CHECK(!bootimg_has_name(img, &parts, name));
	free(img);
}

static void test_guard(void)
{
	static uint8_t block[2 * 512];
	uint32_t first = 0;
	card_up();
	CHECK(emmc_write(BOOT_FIRST, 1, block) == EMMC_REFUSED);
	CHECK(emmc_update_unlock("boot", 0, &first) &&
	      emmc_update_unlock("boot", BOOT_BLOCKS + 1, &first));
	CHECK(emmc_write(BOOT_FIRST, 1, block) == EMMC_REFUSED);
	CHECK(!emmc_update_unlock("boot", 4, &first) && first == BOOT_FIRST);
	CHECK(emmc_write(BOOT_FIRST - 1, 2, block) == EMMC_REFUSED);
	CHECK(emmc_write(BOOT_FIRST + 3, 2, block) == EMMC_REFUSED);
	CHECK(emmc_write(BOOT_FIRST + 4, 1, block) == EMMC_REFUSED);
	CHECK(emmc_write(CACHE_FIRST, 1, block) == EMMC_REFUSED);
	CHECK(emmc_write(0, 1, block) == EMMC_REFUSED);
	CHECK(!writes);
	CHECK(!emmc_write(BOOT_FIRST + 2, 2, block) && writes == 1);
	emmc_update_lock();
	CHECK(emmc_write(BOOT_FIRST + 2, 2, block) == EMMC_REFUSED);

	struct emmc_range store = { CACHE_FIRST, 8 }, boot = { BOOT_FIRST, 8 };
	CHECK(emmc_set_guard(&boot, 1) && !emmc_set_guard(&store, 1));
	CHECK(emmc_write(BOOT_FIRST, 1, block) == EMMC_REFUSED);
	CHECK(!emmc_update_unlock("boot", 4, &first));
	CHECK(!emmc_write(CACHE_FIRST, 1, block) && !emmc_write(BOOT_FIRST, 1, block));

	card_up();
	CHECK(emmc_write(BOOT_FIRST, 1, block) == EMMC_REFUSED);

	smelt.part_names = twice;
	card_up();
	CHECK(emmc_update_unlock("boot", 4, &first));
	CHECK(emmc_write(BOOT_FIRST, 1, block) == EMMC_REFUSED);
	smelt.part_names = names;
	card_up();
	writes = stray_writes = 0;
}

static void old_image(uint8_t *keep, uint32_t len)
{
	for (uint32_t i = 0; i < BOOT_BLOCKS * 512; i++)
		disk[BOOT_FIRST * 512 + i] = (uint8_t)(i * 13 + (i >> 9));
	memcpy(keep, disk + BOOT_FIRST * 512, len);
}

static void test_update(const uint8_t *img, uint32_t len, const uint8_t *other, uint32_t other_len)
{
	static const struct board tetra = { .name = "tetra",
					    .compatible = "bcm,java",
					    .part_names = names,
					    .part_count = ARRAY_SIZE(names) };
	static const struct board sturgeon = { .name = "sturgeon",
					       .compatible = "huawei,sturgeon",
					       .part_names = names,
					       .part_count = ARRAY_SIZE(names) };
	struct update_info u;
	const char *why = NULL;
	uint8_t *old = malloc(len), *was = malloc(len);
	const uint8_t *boot = disk + BOOT_FIRST * 512;
	old_image(was, len);

	CHECK(!update_check(img, len, &u));
	CHECK(u.token == crc32(0, img, len) && u.first == BOOT_FIRST && u.blocks == len / 512 &&
	      !strcmp(u.partition, "boot") && u.part_blocks == BOOT_BLOCKS);
	uint32_t token = u.token;

	board = &tetra;
	CHECK(update_check(img, len, &u) && !u.token);
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_REFUSED && strstr(why, "tetra"));
	board = &sturgeon;
	CHECK(update_check(img, len, &u));
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_REFUSED);
	board = &smelt;
	board_assumed = true;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_REFUSED &&
	      !strcmp(why, "the watch was not recognised"));
	board_assumed = false;

	why = update_check(other, other_len, &u);
	CHECK(why && !strcmp(why, "no device tree for this watch"));
	CHECK(update_flash(other, other_len, crc32(0, other, other_len), old, &why) ==
	      UPDATE_REFUSED);
	uint32_t plain_len;
	uint8_t *plain = plain_image("moto,smelt", sizeof "moto,smelt", PLAIN_KERNEL, &plain_len);
	why = update_check(plain, plain_len, &u);
	CHECK(why && !strcmp(why, "no device tree behind the kernel"));
	free(plain);
	uint8_t *bad = malloc(len);
	memcpy(bad, img, len);
	bad[len / 2] ^= 0x10;
	CHECK(update_flash(bad, len, crc32(0, bad, len), old, &why) == UPDATE_REFUSED &&
	      !strcmp(why, "checksum does not match"));
	free(bad);

	CHECK(update_flash(img, len, 0, old, &why) == UPDATE_REFUSED);
	CHECK(update_flash(img, len, token ^ 1, old, &why) == UPDATE_REFUSED &&
	      strstr(why, "update check"));
	cable = false;
	percent = 24;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_REFUSED && strstr(why, "battery"));
	percent = 80;
	cable = true;

	entry(0, BOOT_FIRST, len / 512 - 1);
	card_up();
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_REFUSED &&
	      !strcmp(why, "larger than the partition"));
	entry(0, BOOT_FIRST, BOOT_BLOCKS);
	card_up();
	CHECK(!writes && !memcmp(boot, was, len));

	garble = 1;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_ROLLED_BACK);
	CHECK(writes && !stray_writes && !memcmp(boot, was, len) && !memcmp(old, was, len));
	CHECK(strstr(why, "none before"));
	fail_write = 2;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_ROLLED_BACK);
	CHECK(!stray_writes && !memcmp(boot, was, len));
	garble = 1000;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_BROKEN);
	garble = 0;
	CHECK(!stray_writes);
	CHECK(emmc_write(BOOT_FIRST, 1, img) == EMMC_REFUSED);

	old_image(was, len);
	writes = 0;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_DONE);
	CHECK(writes && !stray_writes && !memcmp(boot, img, len));
	CHECK(boot[len] == (uint8_t)(len * 13 + (len >> 9)));
	CHECK(emmc_write(BOOT_FIRST, 1, img) == EMMC_REFUSED);
	writes = 0;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_SAME && !writes);
	free(old);
	free(was);
}

static bool base_refused(uint32_t size, uint32_t crc, const char *why)
{
	uint8_t *base = malloc(size + 1);
	const char *got = update_read_base(base, size, crc);
	free(base);
	if (got && !strcmp(got, why))
		return true;
	printf("update_test: got %s, not %s\n", got ? got : "no refusal", why);
	return false;
}

static void test_base(void)
{
	static const struct board tetra = { .name = "tetra" }, sturgeon = { .name = "sturgeon" };
	static const char *const without_boot[] = { "BOOT", "cache", "recovery" };
	const uint8_t *boot = disk + BOOT_FIRST * 512;
	const uint32_t whole = BOOT_BLOCKS * 512, sizes[] = { 512, 100 * 512, whole };
	uint32_t crc = crc32(0, boot, 512);
	writes = 0;
	card_up();
	for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
		uint8_t *base = malloc(sizes[i]);
		CHECK(!update_read_base(base, sizes[i], crc32(0, boot, sizes[i])));
		CHECK(!memcmp(base, boot, sizes[i]));
		free(base);
	}
	CHECK(base_refused(512, crc ^ 1, "the partition holds another image"));
	CHECK(base_refused(1024, crc, "the partition holds another image"));
	CHECK(base_refused(0, 0, "not a whole number of blocks"));
	CHECK(base_refused(511, crc, "not a whole number of blocks"));
	CHECK(base_refused(whole + 512, crc, "larger than the partition"));

	entry(0, SECTORS - 1, BOOT_BLOCKS);
	card_up();
	CHECK(base_refused(1024, crc, "the partition does not read"));
	entry(0, BOOT_FIRST, BOOT_BLOCKS);
	smelt.part_names = without_boot;
	card_up();
	CHECK(base_refused(512, crc, "no partition for the image"));
	smelt.part_names = names;
	card_up();

	board = &sturgeon;
	CHECK(base_refused(512, crc, "this watch has not started from its boot partition yet"));
	board = &tetra;
	CHECK(base_refused(512, crc, "tetra has not started from its boot partition yet"));
	board = &smelt;
	board_assumed = true;
	CHECK(base_refused(512, crc, "the watch was not recognised"));
	board_assumed = false;
	CHECK(!writes);
}

static bool installed_is(const uint8_t *img, uint32_t len)
{
	uint32_t size, crc;
	const char *why = update_read_installed(BOOT_BLOCKS * 512, &size, &crc);
	if (!why && size == len && crc == crc32(0, img, len))
		return true;
	printf("update_test: got %lu bytes, %s\n", (unsigned long)size, why ? why : "no refusal");
	return false;
}

static bool installed_refused(uint32_t max, const char *why)
{
	uint32_t size = 1, crc = 1;
	const char *got = update_read_installed(max, &size, &crc);
	if (got && !strcmp(got, why) && !size && !crc)
		return true;
	printf("update_test: got %s, not %s\n", got ? got : "no refusal", why);
	return false;
}

static void test_installed(const uint8_t *img, uint32_t len)
{
	static const struct board tetra = { .name = "tetra" }, sturgeon = { .name = "sturgeon" };
	const uint32_t whole = BOOT_BLOCKS * 512;
	uint8_t *boot = disk + BOOT_FIRST * 512, *was = malloc(whole);
	memcpy(was, boot, whole);
	memset(boot, 0xa5, whole);
	memcpy(boot, img, len);
	writes = 0;
	card_up();
	CHECK(installed_is(img, len));
	boot[len] ^= 1;
	CHECK(installed_is(img, len));
	CHECK(installed_refused(len - 512, "parts reach past the end"));
	CHECK(installed_refused(0, "not an Android boot image"));

	/* Its last part ends a page earlier, which only leaves more padding. */
	put32(boot + 40, le32(img + 40) - BOOTIMG_PAGE);
	CHECK(installed_is(boot, len));
	CHECK(installed_refused(len - BOOTIMG_PAGE, "larger than the partition"));
	memcpy(boot, img, len);

	put32(boot + 8, 0xfffff000);
	CHECK(installed_refused(UINT32_MAX, "parts reach past the end"));
	put32(boot + 8, whole);
	CHECK(installed_refused(whole, "parts reach past the end"));
	memcpy(boot, img, len);
	boot[0] ^= 1;
	CHECK(installed_refused(whole, "not an Android boot image"));
	boot[0] ^= 1;
	put32(boot + 12, 0x82008000);
	CHECK(installed_refused(whole, "load addresses are not this watch's"));
	memcpy(boot, img, len);

	entry(0, SECTORS - 8, BOOT_BLOCKS);
	memcpy(disk + (SECTORS - 8) * 512, img, 8 * 512);
	card_up();
	CHECK(installed_refused(whole, "the partition does not read"));
	entry(0, BOOT_FIRST, BOOT_BLOCKS);
	card_up();

	board = &sturgeon;
	CHECK(installed_refused(whole, "this watch has not started from its boot partition yet"));
	board = &tetra;
	CHECK(installed_refused(whole, "tetra has not started from its boot partition yet"));
	board = &smelt;
	board_assumed = true;
	CHECK(installed_refused(whole, "the watch was not recognised"));
	board_assumed = false;
	CHECK(!writes);
	memcpy(boot, was, whole);
	free(was);
}

/* An image that starts is the old one or the new one, whatever the card kept of its cache. */
static bool safe(const uint8_t *partition, const uint8_t *was, const uint8_t *now)
{
	return !bootimg_is_image(partition) || !memcmp(partition, was, BOOT_BLOCKS * 512) ||
	       !memcmp(partition, now, BOOT_BLOCKS * 512);
}

/* Cuts the power in each write in turn; returns how many writes there are. */
static unsigned cut_each_write(const uint8_t *img, uint32_t len, const uint8_t *was, bool lands,
			       bool roll_back)
{
	uint8_t *boot = disk + BOOT_FIRST * 512, *kept = flushed + BOOT_FIRST * 512;
	uint8_t *now = malloc(BOOT_BLOCKS * 512), *old = malloc(len);
	uint32_t token = crc32(0, img, len);
	const char *why;
	memcpy(now, was, BOOT_BLOCKS * 512);
	memcpy(now, img, len);
	unsigned without_image = 0, cut = 1;
	for (;; cut++) {
		memcpy(boot, was, BOOT_BLOCKS * 512);
		memcpy(flushed, disk, sizeof disk);
		writes = 0;
		garble_after = garble = roll_back;
		cut_write = cut;
		cut_lands = lands;
		enum update_result result = update_flash(img, len, token, old, &why);
		garble = garble_after = 0;
		if (!unpowered) {
			CHECK(result == (roll_back ? UPDATE_ROLLED_BACK : UPDATE_DONE));
			CHECK(!memcmp(boot, roll_back ? was : now, BOOT_BLOCKS * 512));
			CHECK(!memcmp(disk, flushed, sizeof disk));
			break;
		}
		CHECK(result == UPDATE_BROKEN);
		CHECK(safe(boot, was, now) && safe(kept, was, now));
		memcpy(flushed + last_write * 512, disk + last_write * 512, last_blocks * 512);
		CHECK(safe(kept, was, now));
		without_image += !bootimg_is_image(boot);
		unpowered = false;
		card_up();
		CHECK(update_flash(img, len, token, old, &why) == UPDATE_DONE ||
		      !memcmp(boot, now, BOOT_BLOCKS * 512));
	}
	cut_write = 0;
	CHECK(without_image + 2 >= cut - 1 && without_image);
	free(now);
	free(old);
	return cut - 1;
}

static void test_cut_off(const uint8_t *img, uint32_t len, const uint8_t *other, uint32_t other_len)
{
	uint8_t *boot = disk + BOOT_FIRST * 512;
	uint8_t *was = malloc(BOOT_BLOCKS * 512), *old = malloc(len);
	uint32_t token = crc32(0, img, len);
	const char *why;
	old_image(was, BOOT_BLOCKS * 512);
	memcpy(was, other, other_len);
	unsigned count = cut_each_write(img, len, was, false, false);
	CHECK(count > 3 && cut_each_write(img, len, was, true, false) == count);
	CHECK(cut_each_write(img, len, was, false, true) > count);
	CHECK(cut_each_write(img, len, was, true, true) > count);

	cache_off = true;
	card_up();
	flushes = 0;
	CHECK(cut_each_write(img, len, was, false, false) == count);
	CHECK(cut_each_write(img, len, was, true, true) > count && !flushes);
	cache_off = false;
	card_up();

	memcpy(boot, was, BOOT_BLOCKS * 512);
	writes = 0;
	refuse_flush = true;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_REFUSED && !writes);
	CHECK(!strcmp(why, "the card does not flush its cache"));
	refuse_flush = false;

	/* The header does not go in as written. */
	memcpy(boot, was, BOOT_BLOCKS * 512);
	garble_after = count - 1;
	garble = 1;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_ROLLED_BACK);
	CHECK(!garble && !memcmp(boot, was, BOOT_BLOCKS * 512));
	CHECK(!strcmp(why, "the image did not read back as written"));

	/* Nor does the old one, after the new image was garbled. */
	garble_after = garble = 1;
	garble_write = 2 * count;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_BROKEN && !garble_write);
	CHECK(!bootimg_is_image(boot) && !memcmp(boot + 512, was + 512, BOOT_BLOCKS * 512 - 512));
	memcpy(boot, was, BOOT_BLOCKS * 512);

	/* The old header does not go away. */
	writes = 0;
	fail_write = 1;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_ROLLED_BACK && writes == 1);
	CHECK(!memcmp(boot, was, BOOT_BLOCKS * 512));

	garble_after = 1;
	garble = 1000;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_BROKEN && !bootimg_is_image(boot));
	garble = garble_after = 0;
	CHECK(!stray_writes);
	free(was);
	free(old);
}

static void test_rinato(const uint8_t *with_tree, uint32_t with_tree_len)
{
	static struct board rinato = { .name = "rinato",
				       .compatible = "samsung,rinato",
				       .part_names = rinato_names,
				       .part_count = ARRAY_SIZE(rinato_names) };
	struct update_info info;
	uint32_t len;
	const char *why;
	static const char name[] = "samsung,rinato", other_name[] = "samsung,other";
	uint8_t *img = plain_image(name, sizeof name, PLAIN_KERNEL, &len);
	uint8_t *other = plain_image(other_name, sizeof other_name, PLAIN_KERNEL, &len);
	uint8_t *old = malloc(len), *was = malloc(sizeof disk);
	uint8_t *boot = disk + RINATO_FIRST * 512;
	for (uint32_t i = 0; i < (SECTORS - RINATO_FIRST) * 512; i++)
		boot[i] = (uint8_t)(i * 7 + (i >> 9));
	entry(3, RINATO_FIRST, RINATO_BLOCKS);
	memcpy(was, disk, sizeof disk);
	board = &rinato;
	target_first = RINATO_FIRST;
	writes = stray_writes = 0;
	card_up();

	why = update_check(other, len, &info);
	CHECK(why && !strcmp(why, "not an image for this watch"));
	why = update_check(with_tree, with_tree_len, &info);
	CHECK(why && !strcmp(why, "has more than a kernel"));

	CHECK(!update_check(img, len, &info));
	CHECK(!strcmp(info.partition, "boot") && info.first == RINATO_FIRST &&
	      info.part_blocks == RINATO_BLOCKS && info.blocks == len / 512);
	uint32_t token = info.token;

	uint32_t big_len, fits = RINATO_BLOCKS * 512 - BOOTIMG_PAGE;
	uint8_t *big = plain_image(name, sizeof name, fits, &big_len);
	CHECK(big_len == RINATO_BLOCKS * 512 && !update_check(big, big_len, &info));
	free(big);
	big = plain_image(name, sizeof name, fits + 1, &big_len);
	why = update_check(big, big_len, &info);
	CHECK(why && !strcmp(why, "larger than the partition"));
	CHECK(update_flash(big, big_len, crc32(0, big, big_len), old, &why) == UPDATE_REFUSED);
	free(big);

	rinato.part_names = without_boot;
	card_up();
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_REFUSED &&
	      !strcmp(why, "no partition for the image"));
	rinato.part_names = rinato_names;
	card_up();
	CHECK(!writes);

	garble_after = garble = 1;
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_ROLLED_BACK);
	CHECK(strstr(why, "none before") && writes && !memcmp(disk, was, sizeof disk));
	CHECK(update_flash(img, len, token, old, &why) == UPDATE_DONE);
	CHECK(installed_is(img, len));
	memcpy(was + RINATO_FIRST * 512, img, len);
	CHECK(!stray_writes && !memcmp(disk, was, sizeof disk));
	free(img);
	free(other);
	free(old);
	free(was);
}

/* minnow's boot is the fifth partition inside the extended one. */
static void test_minnow(const uint8_t *img, uint32_t len, const uint8_t *other, uint32_t other_len)
{
	static const char *const minnow_names[] = { "",    "mbm",   "",     "ebr",  "cdt",
						    "pds", "utags", "logo", "boot", "recovery" };
	static const struct board minnow = { .name = "minnow",
					     .compatible = "mot,omap3-minnow",
					     .part_names = minnow_names,
					     .part_count = ARRAY_SIZE(minnow_names) };
	static const uint32_t part[][2] = {
		{ 4096, 256 }, { 4352, 256 },         { 4608, 256 },
		{ 4864, 256 }, { 5120, BOOT_BLOCKS }, { 6144, 1024 },
	};
	const uint32_t extended = 3072, boot_first = part[4][0];
	struct update_info info;
	const char *why;
	uint8_t *old = malloc(len), *was = malloc(sizeof disk);
	for (uint32_t i = 0; i < sizeof disk; i++)
		disk[i] = (uint8_t)(i * 11 + (i >> 9));
	memset(disk, 0, 512);
	entry(0, 256, 256);
	entry(1, 1024, 1024);
	entry(2, 2048, 1024);
	entry_in(0, 3, 0x05, extended, SECTORS - extended);
	for (unsigned i = 0; i < ARRAY_SIZE(part); i++) {
		uint32_t link = extended + i;
		memset(disk + link * 512, 0, 512);
		entry_in(link, 0, 0x83, part[i][0] - link, part[i][1]);
		if (i + 1 < ARRAY_SIZE(part))
			entry_in(link, 1, 0x05, i + 1, 1);
	}
	memcpy(was, disk, sizeof disk);
	board = &minnow;
	target_first = boot_first;
	writes = stray_writes = 0;
	card_up();

	why = update_check(other, other_len, &info);
	CHECK(why && !strcmp(why, "no device tree for this watch"));
	CHECK(!update_check(img, len, &info));
	CHECK(!strcmp(info.partition, "boot") && info.first == boot_first &&
	      info.part_blocks == BOOT_BLOCKS && info.blocks == len / 512);

	/* A chain that ends before boot. */
	uint8_t *signature = disk + (extended + 4) * 512 + 510;
	*signature = 0;
	CHECK(!emmc_init(true));
	CHECK(update_flash(img, len, info.token, old, &why) == UPDATE_REFUSED &&
	      !strcmp(why, "no partition table"));
	*signature = 0x55;
	card_up();
	CHECK(!writes);

	CHECK(update_flash(img, len, crc32(0, img, len), old, &why) == UPDATE_DONE);
	CHECK(installed_is(img, len));
	memcpy(was + boot_first * 512, img, len);
	CHECK(writes && !stray_writes && !memcmp(disk, was, sizeof disk));
	free(old);
	free(was);
}

static void say(const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	vsnprintf(said, sizeof said, fmt, args);
	va_end(args);
}

static bool answers(const char *command, const char *want_said)
{
	said[0] = 0;
	update_command(command, say);
	if (strstr(said, want_said))
		return true;
	printf("update_test: %s: got %s, not %s\n", command, said, want_said);
	return false;
}

static void test_ram_boot(uint8_t *img, uint32_t len, uint8_t *other, uint32_t other_len)
{
	static const struct board sturgeon = { .name = "sturgeon" };
	static const char *const usage[] = { "",
					     "ramboot",
					     "ramboot ",
					     "ramboot 123456789",
					     "ramboot 12g",
					     "ramboot 1 2",
					     "rambooted 1",
					     "flash",
					     "check 1" };
	char command[32], wrong[32], other_command[32];
	uint32_t token = crc32(0, img, len);
	snprintf(command, sizeof command, "ramboot %08x", (unsigned)token);
	snprintf(wrong, sizeof wrong, "ramboot %08x", (unsigned)token ^ 1);
	snprintf(other_command, sizeof other_command, "ramboot %08x",
		 (unsigned)crc32(0, other, other_len));
	card_up();
	writes = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(usage); i++)
		CHECK(answers(usage[i], "usage: "));
	CHECK(answers(command, "push the image to /boot.img first"));

	have_stage = true;
	stage.data = other;
	stage.size = other_len;
	CHECK(answers(other_command, "refused: no device tree for this watch"));
	stage.data = img;
	stage.size = len;
	CHECK(answers(wrong, "refused: not the number update check gave"));
	CHECK(answers("flash 1", "refused: not the number update check gave"));
	img[len / 2] ^= 1;
	CHECK(answers(command, "refused: checksum does not match"));
	img[len / 2] ^= 1;
	board = &sturgeon;
	CHECK(answers(command, "refused: this watch has not started"));
	board = &smelt;
	board_assumed = true;
	CHECK(answers(command, "refused: the watch was not recognised"));
	board_assumed = false;
	CHECK(!started && !stage.pinned);

	start_result = -ENODEV;
	CHECK(answers(command, "refused: this SoC cannot start an image from RAM"));
	start_result = -EBUSY;
	CHECK(answers(command, "refused: the image could not be started"));
	CHECK(!stage.pinned);

	start_result = 0;
	started = NULL;
	CHECK(answers("check", command + strlen("ramboot ")) && !stage.pinned && !started);
	CHECK(answers(command, "starting the image from RAM"));
	CHECK(started == img + BOOTIMG_PAGE && stage.pinned);
	CHECK(answers("check", "refused: an image is starting") && stage.pinned);

	update_cancel_ram_boot();
	CHECK(!stage.pinned);
	CHECK(answers("check", command + strlen("ramboot ")) && !stage.pinned);
	started = NULL;
	CHECK(answers(command, "starting the image from RAM"));
	CHECK(started == img + BOOTIMG_PAGE && stage.pinned);
	CHECK(!writes);
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		printf("usage: update_test <image> <image without smelt's and minnow's trees>\n");
		return 1;
	}
	uint32_t len, other_len;
	uint8_t *img = load(argv[1], &len), *other = load(argv[2], &other_len);
	entry(0, BOOT_FIRST, BOOT_BLOCKS);
	entry(1, CACHE_FIRST, 2048);
	entry(2, 6144, 1024);
	test_image(img, len);
	test_plain_image(img, len);
	test_guard();
	test_update(img, len, other, other_len);
	test_base();
	test_installed(img, len);
	test_cut_off(img, len, other, other_len);
	test_rinato(img, len);
	test_minnow(img, len, other, other_len);
	test_ram_boot(img, len, other, other_len);
	free(img);
	free(other);
	if (failures)
		return 1;
	printf("update_test: ok\n");
	return 0;
}
