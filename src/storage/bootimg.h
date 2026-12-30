#ifndef BOOTIMG_H
#define BOOTIMG_H
#include <stdbool.h>
#include <stdint.h>

#define BOOTIMG_PAGE 2048u

/* Only looks at the magic, so it also takes images that are not from this build. */
bool bootimg_is_image(const uint8_t *img);

struct bootimg_want {
	uint32_t kernel_addr, ramdisk_addr, second_addr, tags_addr;
	/* The largest kernel the bootloader loads whole, 0 for any. */
	uint32_t kernel_max;
	/* For a bootloader that looks for a tree after the last part. */
	bool zero_page;
	/* For a bootloader that takes a kernel alone, which then needs no tree. */
	bool kernel_only;
};

/* In bytes; end includes the last part's padding. */
struct bootimg {
	uint32_t kernel, kernel_size, ramdisk, ramdisk_size, dt, dt_size, end;
	/* The first tree behind the kernel, from the image's start; 0 for none. */
	uint32_t tree;
};

/* Where a bootloader takes its tree from. */
#define BOOTIMG_FIRST    1u
#define BOOTIMG_APPENDED 2u
#define BOOTIMG_TABLE    4u

/* As bootimg_check, but only reads the first page of img, so it finds no tree. */
const char *bootimg_check_header(const uint8_t *img, uint32_t len, const struct bootimg_want *want,
				 struct bootimg *boot);
/* NULL if it is one of this build's images; img must be 4-byte aligned. */
const char *bootimg_check(const uint8_t *img, uint32_t len, const struct bootimg_want *want,
			  struct bootimg *boot);
bool bootimg_has_tree(const uint8_t *img, const struct bootimg *boot, unsigned where,
		      const char *compatible);
/* With the padding that mkbootimg.py adds, from what bootimg_check_header found. */
uint32_t bootimg_get_size(const struct bootimg *boot, const struct bootimg_want *want);
/* Whether the kernel has compatible as a string, as this firmware has for its own watches. */
bool bootimg_has_name(const uint8_t *img, const struct bootimg *boot, const char *compatible);
#endif
