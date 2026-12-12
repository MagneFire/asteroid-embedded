/* The SGX start-up image against what the vendor's own library builds,
 * as asteroid-embedded-notes/tools/sgx/srvinit_emu.py recorded it. Needs
 * the library from a dump of the watch (SGX_LIBSRV_INIT) and the
 * recording (SGX_REFERENCE, build/sgx/init by default); without them it
 * only checks the tables. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu/sgx_image.h"
#include "check.h"
#include "sgx_test_util.h"

#define POOL (4u << 20)
#define PHYS 0x8f000000u

static uint8_t *lib;
static long lib_size;

static bool read_lib(void *ctx, uint32_t off, void *buf, uint32_t len)
{
	if (off + len > (uint32_t)lib_size)
		return false;
	memcpy(buf, lib + off, len);
	return true;
}

static bool read_zero(void *ctx, uint32_t off, void *buf, uint32_t len)
{
	memset(buf, 0, len);
	return true;
}

static void tables(void)
{
	struct sgx_mem m;
	struct sgx_image img;
	struct sgx_reg r[SGX_SCRIPT_MAX];
	uint8_t *pool = calloc(1, POOL);
	sgx_mem_init(&m, pool, PHYS, POOL);
	CHECKF(sgx_image_build(&m, &img, read_zero, NULL), "build");
	CHECKF(img.ccb == 0x0f000000 && img.code[0] == 0x0e400000 && img.code[3] == 0x0e418000,
	       "addresses");
	CHECKF(sgx_ptr(&m, img.host_ctl) && !sgx_ptr(&m, 0x0a000000), "walk");
	uint32_t *pd = (uint32_t *)(void *)pool;
	CHECKF((pd[0x0f000000 >> 22] & 1) && !(pd[0] & 1), "directory");
	CHECKF(sgx_script(&img, SGX_SCRIPT_BEFORE_RESET, r) == 2, "first script");
	CHECKF(sgx_script(&img, SGX_SCRIPT_AFTER_RESET, r) == 33 && r[32].off == 0xa58,
	       "second script");
	CHECKF(sgx_script(&img, SGX_SCRIPT_OFF, r) == 8, "off script");
	CHECKF(sgx_crc32(0, "123456789", 9) == 0xcbf43926, "crc");
	/* A pool too small fails cleanly. */
	sgx_mem_init(&m, pool, PHYS, 64 * 1024);
	CHECKF(!sgx_image_build(&m, &img, read_zero, NULL), "small pool");
	free(pool);
}

static void reference(const char *dir)
{
	struct sgx_mem m;
	struct sgx_image img;
	char path[512], line[256], name[64], which[16];
	uint8_t *pool = calloc(1, POOL);
	sgx_mem_init(&m, pool, PHYS, POOL);
	CHECKF(sgx_crc32(0, lib + SGX_FILE_FIRST, SGX_FILE_END - SGX_FILE_FIRST) == SGX_FILE_CRC,
	       "library is another build");
	CHECKF(sgx_image_build(&m, &img, read_lib, NULL), "build");

	uint32_t addrs[21];
	memcpy(addrs, &img.ccb, sizeof addrs);
	struct sgx_reg scripts[3][SGX_SCRIPT_MAX];
	unsigned counts[3], seen[3] = { 0 }, allocs = 0;
	for (unsigned i = 0; i < 3; i++)
		counts[i] = sgx_script(&img, i, scripts[i]);

	snprintf(path, sizeof path, "%s/init.txt", dir);
	FILE *f = fopen(path, "r");
	if (!f) {
		printf("FAIL no %s (run asteroid-embedded-notes/tools/sgx/flatten.py)\n", path);
		failures++;
		return;
	}
	while (fgets(line, sizeof line, f)) {
		unsigned index, heap, size, flags, addr, off, value;
		if (sscanf(line, "alloc %u %u %x %x %x %63s", &index, &heap, &size, &flags, &addr,
			   name) == 6) {
			allocs++;
			CHECKF(index < 21 && addrs[index] == addr,
			       "allocation %u at %08x, vendor %08x", index, addrs[index], addr);
			if (name[0] == '-' || index >= 21)
				continue;
			long n;
			snprintf(path, sizeof path, "%s/%s", dir, name);
			uint8_t *want = sgx_slurp(path, &n), *got = sgx_ptr(&m, addr);
			CHECKF(want && got && n == (long)size, "allocation %u unreadable", index);
			for (long i = 0; want && got && i < n; i++)
				if (want[i] != got[i]) {
					CHECKF(0,
					       "allocation %u differs at +0x%lx: %02x, vendor %02x",
					       index, i, got[i], want[i]);
					break;
				}
			free(want);
		} else if (sscanf(line, "script %15s %x %x", which, &off, &value) == 3) {
			unsigned s = !strcmp(which, "before") ? 0 :
				     !strcmp(which, "after")  ? 1 :
								2,
				 i = seen[s]++;
			CHECKF(i < counts[s] && scripts[s][i].off == off &&
				       scripts[s][i].value == value,
			       "script %s entry %u: %x = %x, vendor %x = %x", which, i,
			       i < counts[s] ? scripts[s][i].off : 0,
			       i < counts[s] ? scripts[s][i].value : 0, off, value);
		}
	}
	fclose(f);
	CHECKF(allocs == 21, "%u allocations in the reference", allocs);
	for (unsigned i = 0; i < 3; i++)
		CHECKF(seen[i] == counts[i], "script %u: %u entries, vendor %u", i, counts[i],
		       seen[i]);
	free(pool);
}

int main(void)
{
	tables();
	const char *path = getenv("SGX_LIBSRV_INIT"), *dir = getenv("SGX_REFERENCE");
	if (path && (lib = sgx_slurp(path, &lib_size)))
		reference(dir ? dir : "build/sgx/init");
	else {
		printf("sgx_image_test: SKIP: reference not compared, no vendor library (SGX_LIBSRV_INIT)\n");
		if (getenv("SGX_REQUIRE_REFERENCE"))
			failures++;
	}
	if (failures)
		return 1;
	printf("sgx_image_test: ok\n");
	return 0;
}
