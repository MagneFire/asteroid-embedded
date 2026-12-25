#ifndef BOOTIMG_H
#define BOOTIMG_H
#include <stdbool.h>
#include <stdint.h>

#define BOOTIMG_PAGE 2048u

struct bootimg_want {
	uint32_t kernel_addr, ramdisk_addr, second_addr, tags_addr;
	/* The largest kernel the bootloader loads whole, 0 for any. */
	uint32_t kernel_max;
	/* For a bootloader that looks for a tree after the last part. */
	bool zero_page;
};

/* In bytes; end includes the last part's padding. */
struct bootimg {
	uint32_t kernel, kernel_size, ramdisk, ramdisk_size, dt, dt_size, end;
	/* The first tree behind the kernel, from the image's start. */
	uint32_t tree;
};

/* Where a bootloader takes its tree from. */
#define BOOTIMG_FIRST    1u
#define BOOTIMG_APPENDED 2u
#define BOOTIMG_TABLE    4u

/* NULL if it is one of this build's images; img must be 4-byte aligned. */
const char *bootimg_check(const uint8_t *img, uint32_t len, const struct bootimg_want *want,
			  struct bootimg *boot);
bool bootimg_has_tree(const uint8_t *img, const struct bootimg *boot, unsigned where,
		      const char *compatible);
#endif
