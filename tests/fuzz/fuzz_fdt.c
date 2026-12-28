/* The device tree and the kernel command line the bootloader hands over. */
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "lib/fdt.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	/* The size in the header is trusted to be the blob's, so it is cut to the input's. */
	uint8_t *fdt = size >= 40 ? aligned_alloc(8, (size + 7) & ~(size_t)7) : NULL;
	if (fdt) {
		memcpy(fdt, data, size);
		uint32_t total = (uint32_t)fdt[4] << 24 | (uint32_t)fdt[5] << 16 |
				 (uint32_t)fdt[6] << 8 | fdt[7];
		if (total > size)
			for (int i = 0; i < 4; i++)
				fdt[4 + i] = (uint8_t)(size >> (24 - 8 * i));
		if (fdt_is_valid(fdt)) {
			uint32_t len;
			const char *args = fdt_prop(fdt, "/chosen", "bootargs", &len);
			char v[64];
			if (args)
				fdt_get_bootarg(args, len, "androidboot.hardware=", v, sizeof v);
			fdt_prop(fdt, "/", "compatible", &len);
			fdt_prop(fdt, "/soc/i2c", "reg", &len);
		}
		free(fdt);
	}

	char key[16];
	size_t k = size ? 1 + data[0] % 15 : 0;
	if (k > size)
		k = size;
	memcpy(key, data, k);
	key[k] = 0;
	char out[32];
	fdt_get_bootarg((const char *)data, (uint32_t)size, key, out, sizeof out);
	fdt_strlist_has((const char *)data, (uint32_t)size, key);
	return 0;
}
