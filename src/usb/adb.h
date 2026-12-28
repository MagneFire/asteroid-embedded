#ifndef ADB_H
#define ADB_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define ADB_MAX_PAYLOAD 4096
#define ADB_RX_MAX      16384
#define ADB_FILES       8
#define ADB_FILE_MAX    65536
#define ADB_NAME_MAX    128
/* Files named so take a whole MCU flash, on a SoC with room for them. */
#define ADB_BIG_PREFIX "/mcu."
#define ADB_BIG_MAX    0x100000
#define ADB_STAGE_NAME "/boot.img"

/* send() hands one bulk-IN transfer to the USB side, which is done with
 * buf when it returns. It returns false while the previous transfer is
 * still in flight; adb retries the same transfer on a later adb_poll().
 * pump(), if given, runs the USB side once (transfers both ways): a
 * console command running from the main loop waits in it for the host
 * to take its output when a stream's ring is full. */
struct adb_transport {
	bool (*send)(const void *buf, uint32_t len);
	void (*pump)(void);
};

void adb_init(const struct adb_transport *transport, const char *banner_props);
void adb_rx(const void *buf, uint32_t len);
uint32_t adb_get_rx_expected(void);
/* Drops a partly received message, keeping the streams. */
void adb_rx_resync(void);
/* A finished bulk-OUT transfer of queued bytes: len arrived, ok unless
 * it failed. Anything but the size asked for means the framing is lost;
 * a full header in it is still taken. */
void adb_rx_xfer(const void *buf, uint32_t queued, uint32_t len, bool ok);
int adb_get_rx_state(char *buf, size_t size);
void adb_poll(void);
bool adb_is_online(void);
bool adb_has_pending(void);
void adb_reset(void);

struct adb_file {
	char name[ADB_NAME_MAX];
	uint32_t mode, mtime, size, cap;
	bool used, pinned, writing;
	/* Still writing, but what writes it is gone and may come back. */
	bool partial;
	uint8_t *data;
};

struct adb_file *adb_fs_find(const char *name);
/* Fails for a pinned file of that name, or one a push is writing. A
 * partial one is replaced. */
struct adb_file *adb_fs_create(const char *name, uint32_t mode);
struct adb_file *adb_fs_get_entry(unsigned i);
unsigned adb_fs_get_slot_count(void);
/* Does nothing to a pinned file. */
void adb_fs_remove(struct adb_file *file);
/* By name, with or without its leading slash, for the console: NULL
 * once it is gone, or why it stays, pinned or still being pushed. */
const char *adb_fs_rm(const char *name);
/* A pinned file is in use: it is neither replaced nor removed. A file
 * a push is still writing is not pinned (false). */
bool adb_fs_pin(struct adb_file *file, bool on);
bool adb_fs_write(const char *name, uint32_t mode, uint32_t mtime, const void *data, uint32_t size);
#endif
