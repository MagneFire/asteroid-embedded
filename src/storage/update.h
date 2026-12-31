#ifndef UPDATE_H
#define UPDATE_H
#include <stdint.h>
#include "asteroid.h"

struct update_info {
	/* Passed to update_flash to confirm this image. */
	uint32_t token;
	const char *partition;
	uint32_t first, blocks, part_blocks;
};

enum update_result {
	UPDATE_DONE,
	UPDATE_SAME, /* the partition held the image already */
	UPDATE_REFUSED,
	UPDATE_ROLLED_BACK, /* the write failed, the old contents are back */
	UPDATE_BROKEN,      /* and the old contents did not go back either */
};

/* NULL if it may be flashed. */
const char *update_check(const uint8_t *img, uint32_t len, struct update_info *info);
/* old needs len bytes, to put the partition back. */
enum update_result update_flash(const uint8_t *img, uint32_t len, uint32_t token, uint8_t *old,
				const char **why);
const char *update_ram_boot(const uint8_t *img, uint32_t len, uint32_t token);
/* For soc_ram_boot, when the image does not start after all. */
void update_cancel_ram_boot(void);
/* Returns NULL, or why the partition does not hold this image. */
const char *update_read_base(uint8_t *base, uint32_t size, uint32_t crc);
/* The size and CRC-32 of the installed image, which may have up to max bytes.
 * Returns NULL, or why there is none. */
const char *update_read_installed(uint32_t max, uint32_t *size, uint32_t *crc);
void update_command(const char *args, say_fn say);
#endif
