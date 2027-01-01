#ifndef MMU_H
#define MMU_H
#include <stdint.h>

void mmu_init(void);
/* Adds a range to the map, in whole megabytes; soc_memory_map lists the
 * SoC's ranges with it. */
void mmu_map(uint32_t start, uint32_t end, uint32_t attr);
void mmu_map_to(uint32_t start, uint32_t end, uint32_t phys, uint32_t attr);
void mmu_unmap(uint32_t start, uint32_t end);
/* mmu_map_to with the MMU already on. */
void mmu_map_now(uint32_t start, uint32_t end, uint32_t phys, uint32_t attr);
void soc_memory_map(void);

#define MMU_RAM          0x1c0eu /* cached */
#define MMU_RAM_UNCACHED 0x1c02u
#define MMU_READONLY     0x8416u /* device: never read ahead, written or run */
#define MMU_DEVICE       0x0c16u

void dcache_clean_range(const void *addr, uint32_t size);
void dcache_invalidate_range(const void *addr, uint32_t size);
void dcache_clean_invalidate_range(const void *addr, uint32_t size);
void dcache_clean_invalidate_all(void);
/* Takes physical addresses; the code has to be mapped at its own as well. */
void ram_boot_jump(const uint8_t *kernel, uint32_t machtype, const void *tree)
	__attribute__((noreturn));
#endif
