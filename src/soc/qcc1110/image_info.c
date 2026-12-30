/* What the loader reads from the image. tools/pack_qcc1110.py sets the
 * checksum. */
#include "asteroid.h"
#include "bg.h"

struct image_info {
	uint32_t checksum;
	char version[VERSION_SIZE];
};

_Static_assert(VERSION_BASE == IMAGE_INFO_BASE + 4, "the version follows the checksum");
extern const struct image_info image_info;
__attribute__((section(".image_info_place_holder"), used)) const struct image_info image_info = {
	.version = VERSION_NAME,
};
