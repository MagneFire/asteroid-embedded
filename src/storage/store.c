/* Our own data lives in a raw partition, the only place the eMMC write
 * guard allows. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "storage.h"

static uint32_t store_gen;
static struct store_info store;

static int resolve_partition(void)
{
	uint32_t first, count;
	store.part = emmc_get_write_partition();
	if (emmc_part_find(store.part, &first, &count)) {
		store.why = "no such partition";
		return -ENODEV;
	}
	if (board->store_part.count &&
	    (first != board->store_part.first || count != board->store_part.count)) {
		log_printf("storage: %s at %lu+%lu, not %lu+%lu\n", store.part, first, count,
			   board->store_part.first, board->store_part.count);
		store.why = "partition not where the board has it";
		return -EINVAL;
	}
	if (count * EMMC_BLOCK < STORE_MIN_SIZE) {
		store.why = "partition too small";
		return -EINVAL;
	}
	uint32_t max = board->store_part.name ? STORE_MIN_SIZE : STORE_MAX_SIZE;
	if (count > max / EMMC_BLOCK)
		count = max / EMMC_BLOCK;
	store.size = count * EMMC_BLOCK;
	store.segs[0] = (struct store_seg){ 0, first, count };
	store.nsegs = 1;
	store.why = NULL;
	return 0;
}

static bool kv_slot_at(uint32_t lba)
{
	uint8_t b[EMMC_BLOCK];
	return !emmc_read(lba, 1, b) && ((uint32_t)b[0] | (uint32_t)b[1] << 8 |
					 (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24) == KV_MAGIC;
}

/* Either slot is enough, as a write cut short spoils only one. */
static bool store_free(void)
{
	uint32_t lba = store.segs[0].lba;
	if (kv_slot_at(lba) || kv_slot_at(lba + KV_SLOT_SIZE / EMMC_BLOCK))
		return true;
	uint8_t b[EMMC_BLOCK], fill = 0;
	for (uint32_t i = 0; i < store.segs[0].count; i++) {
		if (emmc_read(lba + i, 1, b))
			return false;
		if (!i)
			fill = b[0];
		if (fill && fill != 0xff)
			return false;
		for (unsigned k = 0; k < EMMC_BLOCK; k++)
			if (b[k] != fill)
				return false;
	}
	return true;
}

bool store_is_quiet(void)
{
	return true;
}

uint32_t store_get_quiet_wait_ms(void)
{
	return 0;
}

int store_open(void)
{
	if (store.open && emmc_get_card()->ready && emmc_get_card()->generation == store_gen)
		return 0;
	memset(&store, 0, sizeof store);
	int ret;
	if (!emmc_get_card()->ready && (ret = emmc_init(true)))
		return ret;
	if (!emmc_part_get_count() && (ret = emmc_part_scan()))
		return ret;
	ret = resolve_partition();
	if (ret) {
		store.nsegs = 0;
		log_printf("storage: no store in %s: %s\n", store.part ? store.part : "-",
			   store.why);
		return ret;
	}
	store.open = true;
	store_gen = emmc_get_card()->generation;
	if (board->store_part.name && !store_free())
		store.why = "holds data that is not the store's";
	if (!store.why) {
		struct emmc_range g[ARRAY_SIZE(store.segs)];
		for (unsigned i = 0; i < store.nsegs; i++)
			g[i] = (struct emmc_range){ store.segs[i].lba, store.segs[i].count };
		if (emmc_set_guard(g, store.nsegs))
			store.why = "store outside the write partition";
	}
	store.writable = !store.why;
	log_printf("storage: store %lu bytes in %s, %u runs, %s%s\n", store.size, store.part,
		   store.nsegs,
		   store.writable ? "writable" : "read-only: ", store.why ? store.why : "");
	return 0;
}

const struct store_info *store_get_info(void)
{
	return &store;
}

static int store_io(uint32_t off, void *buf, uint32_t len, bool write)
{
	if (!store.open || !emmc_get_card()->ready || emmc_get_card()->generation != store_gen)
		return -ENODEV;
	if (write && !store.writable)
		return -EINVAL;
	if ((off | len) & (EMMC_BLOCK - 1) || off > store.size || len > store.size - off)
		return -EINVAL;
	uint8_t *p = buf;
	for (unsigned i = 0; i < store.nsegs && len; i++) {
		const struct store_seg *s = &store.segs[i];
		uint32_t end = s->off + s->count * EMMC_BLOCK;
		if (off < s->off || off >= end)
			continue;
		uint32_t k = end - off < len ? end - off : len;
		uint32_t lba = s->lba + (off - s->off) / EMMC_BLOCK;
		int ret = write ? emmc_write(lba, k / EMMC_BLOCK, p) :
				  emmc_read(lba, k / EMMC_BLOCK, p);
		if (ret)
			return ret;
		p += k;
		off += k;
		len -= k;
	}
	return len ? -EIO : 0;
}

int store_read(uint32_t off, void *buf, uint32_t len)
{
	return store_io(off, buf, len, false);
}

int store_write(uint32_t off, const void *buf, uint32_t len)
{
	return store_io(off, (void *)(uintptr_t)buf, len, true);
}
