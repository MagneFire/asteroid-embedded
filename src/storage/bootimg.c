/* Checks an Android boot image; no length in it is trusted. */
#include <string.h>
#include <mbedtls/sha1.h>
#include "bootimg.h"
#include "lib/bytes.h"
#include "lib/fdt.h"

#define HDR_KERNEL_SIZE  8
#define HDR_KERNEL_ADDR  12
#define HDR_RAMDISK_SIZE 16
#define HDR_RAMDISK_ADDR 20
#define HDR_SECOND_SIZE  24
#define HDR_SECOND_ADDR  28
#define HDR_TAGS_ADDR    32
#define HDR_PAGE_SIZE    36
#define HDR_DT_SIZE      40
#define HDR_ID           576

/* Of the images that mkbootimg.py makes. */
#define FILE_ALIGN 4096u

#define ZIMAGE_MAGIC_AT 0x24
#define ZIMAGE_END_AT   0x2c
#define ZIMAGE_MAGIC    0x016f2818u

/* 0 unless all of it lies below end. */
static uint32_t tree_size(const uint8_t *img, uint32_t off, uint32_t end)
{
	if ((off & 3) || off > end || end - off < 40 || !fdt_is_valid(img + off))
		return 0;
	uint32_t size = be32(img + off + 4);
	return size <= end - off ? size : 0;
}

static bool tree_is(const uint8_t *img, uint32_t off, const char *compatible)
{
	uint32_t len;
	const char *list = fdt_prop(img + off, "/", "compatible", &len);
	return list && len && !list[len - 1] && fdt_strlist_has(list, len, compatible);
}

/* mkbootimg.py hashes each part and then its length, also for missing parts. */
static bool id_matches(const uint8_t *img, const struct bootimg *b)
{
	const struct {
		uint32_t off, size;
	} part[] = {
		{ b->kernel, b->kernel_size },
		{ b->ramdisk, b->ramdisk_size },
		{ 0, 0 },
		{ b->dt, b->dt_size },
	};

	uint8_t id[20], size[4];
	mbedtls_sha1_context sha;
	mbedtls_sha1_init(&sha);
	int ret = mbedtls_sha1_starts(&sha);
	for (unsigned i = 0; !ret && i < 4; i++) {
		for (unsigned k = 0; k < 4; k++)
			size[k] = (uint8_t)(part[i].size >> (8 * k));
		ret = mbedtls_sha1_update(&sha, img + part[i].off, part[i].size);
		if (!ret)
			ret = mbedtls_sha1_update(&sha, size, sizeof size);
	}
	if (!ret)
		ret = mbedtls_sha1_finish(&sha, id);
	mbedtls_sha1_free(&sha);
	return !ret && !memcmp(id, img + HDR_ID, sizeof id);
}

bool bootimg_is_image(const uint8_t *img)
{
	return !memcmp(img, "ANDROID!", 8);
}

const char *bootimg_check_header(const uint8_t *img, uint32_t len, const struct bootimg_want *want,
				 struct bootimg *boot)
{
	if (len < BOOTIMG_PAGE || !bootimg_is_image(img))
		return "not an Android boot image";
	if (len % 512)
		return "not a whole number of blocks";
	if (le32(img + HDR_PAGE_SIZE) != BOOTIMG_PAGE)
		return "page size is not 2048";
	if (le32(img + HDR_SECOND_SIZE))
		return "has a second stage";
	if (want->kernel_only && (le32(img + HDR_RAMDISK_SIZE) || le32(img + HDR_DT_SIZE)))
		return "has more than a kernel";
	if (le32(img + HDR_KERNEL_ADDR) != want->kernel_addr ||
	    le32(img + HDR_RAMDISK_ADDR) != want->ramdisk_addr ||
	    le32(img + HDR_SECOND_ADDR) != want->second_addr ||
	    le32(img + HDR_TAGS_ADDR) != want->tags_addr)
		return "load addresses are not this watch's";
	const uint32_t size[3] = { le32(img + HDR_KERNEL_SIZE), le32(img + HDR_RAMDISK_SIZE),
				   le32(img + HDR_DT_SIZE) };
	uint32_t off[3], at = BOOTIMG_PAGE;
	for (unsigned i = 0; i < 3; i++) {
		if (size[i] > len - at)
			return "parts reach past the end";
		off[i] = at;
		at += (size[i] + BOOTIMG_PAGE - 1) & ~(BOOTIMG_PAGE - 1);
		if (at > len)
			return "parts reach past the end";
	}
	*boot = (struct bootimg){ off[0], size[0], off[1], size[1], off[2], size[2], at, 0 };
	if (boot->kernel_size < ZIMAGE_END_AT + 4)
		return "no kernel";
	if (want->kernel_max && boot->kernel_size > want->kernel_max)
		return "kernel too large for the bootloader";
	return NULL;
}

const char *bootimg_check(const uint8_t *img, uint32_t len, const struct bootimg_want *want,
			  struct bootimg *boot)
{
	const char *why = bootimg_check_header(img, len, want, boot);
	if (why)
		return why;
	if (want->zero_page) {
		if (len - boot->end < BOOTIMG_PAGE)
			return "no page of zeros at the end";
		for (uint32_t i = 0; i < BOOTIMG_PAGE; i++)
			if (img[boot->end + i])
				return "no page of zeros at the end";
	}
	if (!id_matches(img, boot))
		return "checksum does not match";
	const uint8_t *kernel = img + boot->kernel;
	uint32_t tree = le32(kernel + ZIMAGE_END_AT);
	if (le32(kernel + ZIMAGE_MAGIC_AT) != ZIMAGE_MAGIC || tree >= boot->kernel_size ||
	    !tree_size(img, boot->kernel + tree, boot->kernel + boot->kernel_size))
		return want->kernel_only ? NULL : "no device tree behind the kernel";
	boot->tree = boot->kernel + tree;
	return NULL;
}

uint32_t bootimg_get_size(const struct bootimg *boot, const struct bootimg_want *want)
{
	uint32_t size = boot->end + (want->zero_page ? BOOTIMG_PAGE : 0);
	return (size + FILE_ALIGN - 1) & ~(FILE_ALIGN - 1);
}

bool bootimg_has_tree(const uint8_t *img, const struct bootimg *b, unsigned where,
		      const char *compatible)
{
	uint32_t end = b->kernel + b->kernel_size, size;
	if (where & (BOOTIMG_FIRST | BOOTIMG_APPENDED))
		for (uint32_t off = b->tree; (size = tree_size(img, off, end)); off += size) {
			if (tree_is(img, off, compatible))
				return true;
			if (!(where & BOOTIMG_APPENDED))
				break;
		}
	end = b->dt + b->dt_size;
	if ((where & BOOTIMG_TABLE) && b->dt_size >= 12 && !memcmp(img + b->dt, "QCDT", 4))
		for (uint32_t off = b->dt + BOOTIMG_PAGE; off < end; off += BOOTIMG_PAGE)
			if (tree_size(img, off, end) && tree_is(img, off, compatible))
				return true;
	return false;
}

bool bootimg_has_name(const uint8_t *img, const struct bootimg *boot, const char *compatible)
{
	const uint8_t *kernel = img + boot->kernel;
	uint32_t len = (uint32_t)strlen(compatible) + 1;
	for (uint32_t i = 0; len <= boot->kernel_size && i <= boot->kernel_size - len; i++)
		if (kernel[i] == (uint8_t)*compatible && !memcmp(kernel + i, compatible, len))
			return true;
	return false;
}
