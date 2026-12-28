#ifndef EMMC_H
#define EMMC_H
#include <stdint.h>
#include <stdbool.h>

#define EMMC_BLOCK 512u

struct emmc_info {
	bool ready, sector_mode, high_speed, power_control;
	unsigned bus_width;
	uint32_t generation, clock_hz, sectors, ocr, rca, mci_version, caps;
	uint32_t cid[4], csd[4];
	uint8_t ext_csd[512];
};

struct emmc_part {
	char name[37];
	uint32_t first, count;
};

int emmc_init(bool fast) __attribute__((warn_unused_result));
const struct emmc_info *emmc_get_card(void);
int emmc_read(uint32_t lba, uint32_t count, void *buf) __attribute__((warn_unused_result));
int emmc_flush(void) __attribute__((warn_unused_result));
int emmc_sleep(bool asleep) __attribute__((warn_unused_result));
int emmc_power_off(void);
void emmc_idle(void);
uint32_t emmc_get_next_ms(void);
#define EMMC_REFUSED (-10)
int emmc_write(uint32_t lba, uint32_t count, const void *buf) __attribute__((warn_unused_result));

const char *emmc_get_write_partition(void);

int emmc_part_scan(void) __attribute__((warn_unused_result));
unsigned emmc_part_get_count(void);
const struct emmc_part *emmc_part_get(unsigned i);
int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
	__attribute__((warn_unused_result));

struct emmc_range {
	uint32_t first, count;
};

int emmc_set_guard(const struct emmc_range *ranges, unsigned count)
	__attribute__((warn_unused_result));
/* Unlocks the first count blocks of the partition until locked again. */
int emmc_update_unlock(const char *partition, uint32_t count, uint32_t *first)
	__attribute__((warn_unused_result));
void emmc_update_lock(void);

#endif
