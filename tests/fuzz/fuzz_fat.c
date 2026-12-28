/* A FAT12, FAT16 or FAT32 volume: open it and read the paths the firmware looks up. */
#include <stdint.h>
#include "asteroid.h"
#include "storage/fat.h"
#include "disk.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static struct fat fs;
	static uint8_t buf[8192];
	struct fat_file f;
	disk_set(data, size);
	if (fat_open_lba(&fs, "fuzz", 0, disk_sectors))
		return 0;
	static const char *const paths[] = { "/", "/EFI", "/EFI/BOOT/BOOTX64.EFI", "/a/b/c",
					     "/LONGFILENAME.TXT" };
	for (unsigned i = 0; i < sizeof paths / sizeof *paths; i++)
		if (!fat_lookup(&fs, paths[i], &f)) {
			(void)fat_read(&fs, &f, 0, buf, sizeof buf);
			(void)fat_read(&fs, &f, f.size / 2, buf, sizeof buf);
		}
	return 0;
}
