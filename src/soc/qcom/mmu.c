/* The memory maps, from the regions in memmap.h.
 * APQ8026, flat:
 *   DRAM bank 0                              normal, write-back
 *   SMEM, in the gap between the banks       normal, uncached; the carve-outs
 *                                            in the rest of the gap are left out
 *   DRAM bank 1                              normal, write-back, except the
 *                                            GPU's ring buffer and command memory
 *                                            and the section holding the
 *                                            persistent log
 *   peripherals (APCS, clock/PMIC arbiter, TLMM, hardware mutexes, multimedia,
 *   IMEM) device, XN
 * APQ8009W, DRAM moved down by phys_offset: the same, with the carve-outs
 * left out but SMEM, and the peripherals moved up to IO_8009_BASE. The
 * persistent log's section is Linux's ramoops section instead, and that
 * is left out of the DRAM above it.
 * SDA429W: as the APQ8009W, with a larger hole and the persistent log at
 * its start. */
#include "asteroid.h"
#include "soc/mmu.h"

static void map_ram(uint32_t from, uint32_t to, uint32_t attr)
{
	mmu_map_to(from, to, from + phys_offset, attr);
}

void soc_memory_map(void)
{
	uint32_t log_phys = chip_is_429() ? RAMOOPS_429_PHYS : RAMOOPS_8009_PHYS;
	if (chip_is_429()) {
		map_ram(DRAM0_BASE, HOLE_429_BASE, MMU_RAM);
		map_ram(SMEM_429_BASE, SMEM_429_END, MMU_RAM_UNCACHED);
		map_ram(HOLE_429_END, DRAM_END, MMU_RAM);
		mmu_map_to(IO_8009_BASE, IO_8009_BASE + IO_8009_SIZE, 0, MMU_DEVICE);
	} else if (phys_offset) {
		map_ram(DRAM0_BASE, HOLE_8009_BASE, MMU_RAM);
		map_ram(SMEM_8009_BASE, SMEM_8009_END, MMU_RAM_UNCACHED);
		map_ram(HOLE_8009_END, RAMOOPS_8009_PHYS - PHYS_OFFSET_8009, MMU_RAM);
		mmu_map_to(IO_8009_BASE, IO_8009_BASE + IO_8009_SIZE, 0, MMU_DEVICE);
	} else {
		mmu_map(DRAM0_BASE, DRAM0_END, MMU_RAM);
		mmu_map(SMEM_BASE, SMEM_END, MMU_RAM_UNCACHED);
		mmu_map(DRAM1_BASE, DRAM_END, MMU_RAM);
		mmu_map(0xf9000000, 0xfa000000, MMU_DEVICE);
		mmu_map(0xfc100000, 0xfc200000, MMU_DEVICE);
		mmu_map(0xfc400000, 0xfc500000, MMU_DEVICE);
		mmu_map(0xfd400000, 0xfd600000, MMU_DEVICE);
		mmu_map(0xfd800000, 0xfdc00000, MMU_DEVICE);
		mmu_map(0xfe800000, 0xfe900000, MMU_DEVICE);
	}
	if (phys_offset) {
		/* cpu_resume turns the MMU on before it jumps to its link address. */
		uint32_t pa = ((uint32_t)(uintptr_t)cpu_resume + phys_offset) & ~0xfffffu;
		mmu_map_to(pa, pa + 0x100000, pa, MMU_RAM);
	}
	map_ram(GPU_MEM_BASE, GPU_MEM_BASE + GPU_MEM_SIZE, MMU_RAM_UNCACHED);
	uint32_t log = RAMOOPS_BASE & ~0xfffffu;
	mmu_map_to(log, log + 0x100000, phys_offset ? log_phys : log, MMU_RAM_UNCACHED);
}
