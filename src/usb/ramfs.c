/* The files adb push/pull see: a fixed table of named RAM buffers, gone
 * on reboot. Names under ADB_BIG_PREFIX may get the big buffers. */
#include <string.h>
#include "asteroid.h"
#include "adb.h"

#ifdef SOC_ADB_BIG_FILES
#define BIG_FILES SOC_ADB_BIG_FILES
#else
#define BIG_FILES 0
#endif
#if defined(STAGE_BASE) && !defined(HOST_TEST)
#define STAGE_FILES 1
#else
#define STAGE_FILES 0
#endif
#define STAGE_SLOT (ADB_FILES + BIG_FILES)
#define SLOTS      (STAGE_SLOT + STAGE_FILES)

static struct adb_file files[SLOTS];
static uint8_t small[ADB_FILES][ADB_FILE_MAX];
#if BIG_FILES
static uint8_t big[BIG_FILES][ADB_BIG_MAX];
#endif

struct adb_file *adb_fs_find(const char *name)
{
	for (unsigned i = 0; i < SLOTS; i++)
		if (files[i].used && !strcmp(files[i].name, name))
			return &files[i];
	return NULL;
}

static bool in_transfer(const struct adb_file *file)
{
	return file->writing && !file->partial;
}

static bool big_name(const char *name)
{
	return BIG_FILES && !strncmp(name, ADB_BIG_PREFIX, strlen(ADB_BIG_PREFIX));
}

static struct adb_file *create(const char *name, uint32_t mode, bool want_big)
{
	size_t n = strlen(name);
	if (n >= ADB_NAME_MAX)
		return NULL;
	struct adb_file *f = adb_fs_find(name);
	if (f && (f->pinned || in_transfer(f)))
		return NULL;
	if (STAGE_FILES && !f && !strcmp(name, ADB_STAGE_NAME))
		f = &files[STAGE_SLOT];
	for (unsigned i = ADB_FILES; want_big && !f && i < STAGE_SLOT; i++)
		if (!files[i].used)
			f = &files[i];
	for (unsigned i = 0; !f && i < ADB_FILES; i++)
		if (!files[i].used)
			f = &files[i];
	if (!f)
		return NULL;
	unsigned i = (unsigned)(f - files);
	f->data = small[i < ADB_FILES ? i : 0];
	f->cap = ADB_FILE_MAX;
#if BIG_FILES
	if (i >= ADB_FILES && i < STAGE_SLOT) {
		f->data = big[i - ADB_FILES];
		f->cap = ADB_BIG_MAX;
	}
#endif
#if STAGE_FILES
	if (i == STAGE_SLOT) {
		f->data = (uint8_t *)STAGE_BASE;
		f->cap = STAGE_SIZE / 2;
	}
#endif
	memcpy(f->name, name, n + 1);
	f->mode = mode;
	f->mtime = 0;
	f->size = 0;
	f->used = true;
	f->writing = f->partial = false;
	return f;
}

/* A push's size is not known up front: names for MCU images get a big
 * buffer while there is one left. */
struct adb_file *adb_fs_create(const char *name, uint32_t mode)
{
	return create(name, mode, big_name(name));
}

struct adb_file *adb_fs_get_entry(unsigned i)
{
	return i < SLOTS && files[i].used ? &files[i] : NULL;
}

unsigned adb_fs_get_slot_count(void)
{
	return SLOTS;
}

void adb_fs_remove(struct adb_file *f)
{
	if (!f->pinned)
		f->used = false;
}

const char *adb_fs_rm(const char *name)
{
	struct adb_file *f = adb_fs_find(name);
	if (!f && *name == '/')
		f = adb_fs_find(name + 1);
	else if (!f && strlen(name) < ADB_NAME_MAX - 1) {
		char slashed[ADB_NAME_MAX] = "/";
		memcpy(slashed + 1, name, strlen(name) + 1);
		f = adb_fs_find(slashed);
	}
	if (!f)
		return "no such file";
	if (f->pinned)
		return "in use";
	if (in_transfer(f))
		return "still being pushed";
	f->used = false;
	return NULL;
}

bool adb_fs_pin(struct adb_file *f, bool on)
{
	if (on && f->writing)
		return false;
	f->pinned = on;
	return true;
}

bool adb_fs_write(const char *name, uint32_t mode, uint32_t mtime, const void *data, uint32_t size)
{
	struct adb_file *f = create(name, mode, size > ADB_FILE_MAX && big_name(name));
	if (!f)
		return false;
	if (size > f->cap) {
		adb_fs_remove(f);
		return false;
	}
	memcpy(f->data, data, size);
	f->size = size;
	f->mtime = mtime;
	return true;
}
