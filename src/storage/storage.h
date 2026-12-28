#ifndef STORAGE_H
#define STORAGE_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "emmc.h"
#include "ext4.h"

#define STORE_MIN_SIZE (36u * 1024)
#define STORE_MAX_SIZE (1024u * 1024)

struct store_seg {
	uint32_t off, lba, count;
};

struct store_info {
	bool open, writable;
	const char *part, *why;
	uint32_t size;
	unsigned nsegs;
	struct store_seg segs[16];
};

int storage_mount(void) __attribute__((warn_unused_result));
int storage_read_file(const char *part, const char *path, void *buf, uint32_t len)
	__attribute__((warn_unused_result));
struct ext4 *storage_get_userdata(void);
struct ext4 *storage_get_rootfs(void);
const char *storage_get_rootfs_where(void);
struct ext4 *storage_resolve(const char *path, const char **rest);

int store_open(void) __attribute__((warn_unused_result));
const struct store_info *store_get_info(void);
int store_read(uint32_t off, void *buf, uint32_t len) __attribute__((warn_unused_result));
int store_write(uint32_t off, const void *buf, uint32_t len) __attribute__((warn_unused_result));
#ifndef STORE_FLASH_BASE
static inline const uint8_t *store_map(uint32_t off)
{
	return NULL;
}
#elif defined(HOST_TEST)
const uint8_t *store_map(uint32_t off);
#else
static inline const uint8_t *store_map(uint32_t off)
{
	return (const uint8_t *)(uintptr_t)(STORE_FLASH_BASE + off);
}
#endif
/* Whether a write that can mask interrupts for long may go now; the
 * ones that can wait hold off while it is false. */
bool store_is_quiet(void);
/* How long until it is at the earliest, 0 when it is now. */
uint32_t store_get_quiet_wait_ms(void);

#ifndef KV_SLOT_SIZE
#define KV_SLOT_SIZE (16u * 1024)
#endif
/* Bytes at the end of a slot that the records stay out of. */
#ifndef KV_SLOT_TAIL
#define KV_SLOT_TAIL 0u
#endif
#define KV_MAGIC     0x564b4541u
#define KV_KEY_MAX   32u
#define KV_VALUE_MAX 1024u

/* Next to the errno codes, so these don't overlap with them. */
enum {
	KV_NOT_FOUND = -400,
	KV_FULL,
	KV_NO_STORE
};

int kv_load(void);
int kv_get(const char *key, void *buf, unsigned size);
int kv_set(const char *key, const void *val, unsigned len);
int kv_del(const char *key);
int kv_wipe(const char *const *keep, unsigned count);
typedef void (*kv_each_fn)(const char *key, const uint8_t *val, unsigned len, void *ctx);
int kv_each(kv_each_fn fn, void *ctx);
uint32_t kv_get_seq(void);

void crashlog_poll(uint32_t now);
void crashlog_command(const char *args, void (*say)(const char *fmt, ...));
#endif
