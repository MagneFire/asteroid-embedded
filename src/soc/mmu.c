/* A map with 1 MiB sections, flat unless the SoC moves DRAM. The SoC
 * lists its DRAM and its peripherals (soc_memory_map); everything else
 * is unmapped, so a wild pointer aborts instead of corrupting. */
#include "asteroid.h"
#include "soc/mmu.h"

extern uint32_t __mmu_l1[];

/* Set by start.S before it clears the bss. */
__attribute__((section(".data"))) uint32_t phys_offset;

void mmu_map_to(uint32_t start, uint32_t end, uint32_t phys, uint32_t attr)
{
	for (uint32_t section = start >> 20; section < (end >> 20); section++, phys += 0x100000)
		__mmu_l1[section] = (phys & 0xfff00000) | attr;
}

void mmu_map(uint32_t start, uint32_t end, uint32_t attr)
{
	mmu_map_to(start, end, start, attr);
}

void mmu_init(void)
{
	for (int i = 0; i < 4096; i++)
		__mmu_l1[i] = 0;
	soc_memory_map();

	dsb();
	uint32_t ttbr = dma_addr(__mmu_l1);
	__asm__ volatile("mcr p15, 0, %0, c2, c0, 2" ::"r"(0));    /* TTBCR N=0 */
	__asm__ volatile("mcr p15, 0, %0, c2, c0, 0" ::"r"(ttbr)); /* TTBR0 */
	__asm__ volatile("mcr p15, 0, %0, c3, c0, 0" ::"r"(1));    /* DACR: domain 0 client */
	__asm__ volatile("mcr p15, 0, %0, c8, c7, 0" ::"r"(0));    /* TLBIALL */
	dsb();
	isb();
	uint32_t sctlr;
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
	sctlr |= (1 << 0) | (1 << 2) | (1 << 11) | (1 << 12); /* M, C, Z, I */
	sctlr &= ~(1 << 1);                                   /* A: allow unaligned */
	__asm__ volatile("mcr p15, 0, %0, c1, c0, 0" ::"r"(sctlr));
	isb();
}

/* With the MMU on: table walks do not look in the cache, and the TLB may
 * hold the old entries. */
static void mmu_sync(uint32_t start, uint32_t end)
{
	dcache_clean_range(&__mmu_l1[start >> 20], ((end - start) >> 20) * 4);
	__asm__ volatile("mcr p15, 0, %0, c8, c7, 0" ::"r"(0)); /* TLBIALL */
	__asm__ volatile("mcr p15, 0, %0, c7, c5, 6" ::"r"(0)); /* BPIALL */
	dsb();
	isb();
}

void mmu_unmap(uint32_t start, uint32_t end)
{
	for (uint32_t section = start >> 20; section < (end >> 20); section++)
		__mmu_l1[section] = 0;
	mmu_sync(start, end);
}

void mmu_map_now(uint32_t start, uint32_t end, uint32_t phys, uint32_t attr)
{
	mmu_map_to(start, end, phys, attr);
	mmu_sync(start, end);
}

#define CACHE_LINE 64u

void dcache_clean_range(const void *addr, uint32_t size)
{
	if (!size)
		return;
	uintptr_t a = (uintptr_t)addr & ~(CACHE_LINE - 1), e = (uintptr_t)addr + size;
	dmb();
	for (; a < e; a += CACHE_LINE)
		__asm__ volatile("mcr p15, 0, %0, c7, c10, 1" ::"r"(a));
	dsb();
}

void dcache_invalidate_range(const void *addr, uint32_t size)
{
	if (!size)
		return;
	uintptr_t a = (uintptr_t)addr & ~(CACHE_LINE - 1), e = (uintptr_t)addr + size;
	dmb();
	for (; a < e; a += CACHE_LINE)
		__asm__ volatile("mcr p15, 0, %0, c7, c6, 1" ::"r"(a));
	dsb();
}

void dcache_clean_invalidate_range(const void *addr, uint32_t size)
{
	if (!size)
		return;
	uintptr_t a = (uintptr_t)addr & ~(CACHE_LINE - 1), e = (uintptr_t)addr + size;
	dmb();
	for (; a < e; a += CACHE_LINE)
		__asm__ volatile("mcr p15, 0, %0, c7, c14, 1" ::"r"(a));
	dsb();
}
