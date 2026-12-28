#include "posix.h"
#include "asteroid.h"
#include "storage/emmc.h"
#include "storage/storage.h"
#include "sim.h"

#define STORE_SIZE (256u * 1024)

static struct store_info store;
static const struct emmc_info card = { .ready = true };
static int store_fd = -1;

const struct emmc_info *emmc_get_card(void)
{
	return &card;
}

int store_open(void)
{
	char path[512];
	if (store_fd < 0)
		store_fd = open(sim_get_state_path("store.bin", path, sizeof path),
				O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (store_fd < 0 || ftruncate(store_fd, STORE_SIZE)) {
		store.why = "no store file";
		return -EIO;
	}
	store.open = store.writable = true;
	store.size = STORE_SIZE;
	return 0;
}

const struct store_info *store_get_info(void)
{
	return &store;
}

int store_read(uint32_t off, void *buf, uint32_t len)
{
	if (store_fd < 0)
		return -ENODEV;
	if ((off | len) & (EMMC_BLOCK - 1) || off > STORE_SIZE || len > STORE_SIZE - off)
		return -EINVAL;
	return pread(store_fd, buf, len, off) == (ssize_t)len ? 0 : -EIO;
}

int store_write(uint32_t off, const void *buf, uint32_t len)
{
	if (store_fd < 0)
		return -ENODEV;
	if ((off | len) & (EMMC_BLOCK - 1) || off > STORE_SIZE || len > STORE_SIZE - off)
		return -EINVAL;
	return pwrite(store_fd, buf, len, off) == (ssize_t)len ? 0 : -EIO;
}

bool store_is_quiet(void)
{
	return true;
}

uint32_t store_get_quiet_wait_ms(void)
{
	return 0;
}

void emmc_idle(void)
{
}
