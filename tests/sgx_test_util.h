/* File reading helper shared by the SGX host tests. */
#ifndef SGX_TEST_UTIL_H
#define SGX_TEST_UTIL_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint8_t *sgx_slurp(const char *path, long *size)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	rewind(f);
	uint8_t *p = malloc((size_t)n + 1);
	if (fread(p, 1, (size_t)n, f) != (size_t)n)
		exit(2);
	fclose(f);
	if (size)
		*size = n;
	return p;
}

#endif
