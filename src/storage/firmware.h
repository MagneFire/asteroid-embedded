#ifndef FIRMWARE_H
#define FIRMWARE_H
#include <stdint.h>

/* Vendor firmware from the system partition. */
const void *firmware_get(const char *name, uint32_t *size);
/* Part of a file of that partition by its path: the bytes read, or
 * negative. */
int firmware_read(const char *path, uint32_t off, void *buf, uint32_t len)
	__attribute__((warn_unused_result));
/* The same from a file on another partition, NULL for the firmware's. */
int firmware_read_from(const char *part, const char *path, uint32_t off, void *buf, uint32_t len)
	__attribute__((warn_unused_result));
#endif
