/* The memory map as the firmware sees it: every fixed DRAM region it
 * uses, in one place, checked against each other. The APQ8026 has DRAM
 * at address 0 and runs with it as it is. The APQ8009W's and the SDA429W's
 * DRAM starts at PHYS_OFFSET_8009, and start.S maps it down to the same
 * addresses, so one layout serves all of them and keeps clear of what any
 * reserves, apart from the layers and the screenshot, which the SDA429W
 * has higher up.
 * The bootloader loads the image at IMG_BASE and passes a device tree,
 * which board_detect reads before anything else is written. The MMU
 * table (mmu.c) and the linker script (ld/asteroid.ld.in, preprocessed)
 * are built from these names, so a change here moves everything. */
#ifndef MEMMAP_H
#define MEMMAP_H

#define DRAM0_BASE 0x00000000
#define DRAM0_END  0x02f00000 /* first bank: image, stacks, MMU table */
#define IMG_BASE   0x00008000
#define IMG_END    0x01e00000 /* the bootloader's device tree */
#define SMEM_BASE  0x03000000 /* shared memory with the RPM */
#define SMEM_END   0x03100000 /* the rest of the gap is carve-outs */
#define DRAM1_BASE 0x04700000 /* second bank */
#define DRAM_END   0x20000000 /* 512 MiB */
#define RAM_SIZE   0x20000000 /* the least any of its watches has */

#define FB_BASE             0x05000000 /* two inherited frame buffers */
#define FB_SIZE             0x01000000
#define UI_LAYER_LOW_BASE   0x06000000 /* one RGBA layer per panel */
#define UI_LAYER_STRIDE     0x00100000
#define UI_LAYER_SIZE       0x00700000
#define SCREENSHOT_LOW_BASE 0x06800000 /* layer copy plus JPEG */
#define SCREENSHOT_SIZE     0x00200000
#define UI_HEAP_BASE        0x0a000000 /* the Slint heap */
#define UI_HEAP_SIZE        0x04000000

/* The APQ8009W: DRAM is mapped from here, the splash screen the
 * bootloader draws sits in the APQ8026's SMEM gap, and its secure
 * world, shared memory and firmware carve-outs fill the hole below,
 * which only gets SMEM mapped, uncached. */
#define PHYS_OFFSET_8009 0x80000000
#define HOLE_8009_BASE   0x07a00000
#define SMEM_8009_BASE   0x07d00000
#define SMEM_8009_END    0x07e00000
#define HOLE_8009_END    0x09700000
#define IO_8009_BASE     0x40000000 /* its peripherals, from address 0 up */
#define IO_8009_SIZE     0x0c000000
/* The section its Linux reserves for ramoops, at the top of DRAM: the
 * persistent log is mapped there, so that Linux can read it after a reset. */
#define RAMOOPS_8009_PHYS 0x9ff00000
/* The region the secure world loads the WCNSS firmware into, inside the
 * UI heap: a watch that starts it has the heap begin after it. */
#define WCNSS_8009_BASE 0x0a600000
#define WCNSS_8009_END  0x0ab00000
/* beluga's carve-outs reach further, over the UI heap: its modem and
 * peripheral regions, which the secure world may lock. They stay unmapped
 * until the board is known, and beluga's heap sits higher instead, clear
 * of its stock ramoops (0x93100000) and the one in its bootloader's
 * layout (0x9fa80000). */
#define HOLE_BELUGA_END   0x0d800000
#define UI_HEAP_HIGH_BASE 0x14000000
/* beluga's WCNSS region, its peripheral carve-out at the end of that
 * hole: mapped only while the firmware is loaded into it. */
#define WCNSS_BELUGA_BASE 0x0d200000
#define WCNSS_BELUGA_END  0x0d800000

/* The SDA429W: the log is in the section below the carve-outs of its
 * secure world, modem and other processors. They fill the hole from there
 * on, which only gets SMEM mapped, uncached: a cached mapping lets the
 * processor read ahead into them, which the secure world may answer with a
 * reset. The layers sit above the splash screen, at 0x90000000. */
#define HOLE_429_BASE       0x05800000
#define RAMOOPS_429_PHYS    0x85800000
#define SMEM_429_BASE       0x06300000
#define SMEM_429_END        0x06400000
#define HOLE_429_END        0x0a300000
#define FB_429_SIZE         0x00800000
#define UI_LAYER_429_BASE   0x12000000
#define SCREENSHOT_429_BASE 0x12800000

#define STAGE_BASE   0x18000000 /* a pushed boot image and the one it replaces */
#define STAGE_SIZE   0x02000000
#define GPU_MEM_BASE 0x1e000000 /* ring buffer, command and vertex memory */
#define GPU_MEM_SIZE 0x00f00000
#define RAMOOPS_BASE 0x1ef80000 /* log and fault records across a warm reset */
#define RAMOOPS_SIZE 0x00080000
/* Shared with the secure world of the SDA429W, for its apps: uncached from
 * the first use on, and plain DRAM until then. */
#define QSEE_MEM_BASE 0x1f000000
#define QSEE_MEM_SIZE 0x00200000

#if !defined(LINKER_SCRIPT) && !defined(__ASSEMBLER__)
_Static_assert(IMG_BASE < IMG_END && IMG_END <= DRAM0_END, "image outside bank 0");
_Static_assert(DRAM0_END <= SMEM_BASE && SMEM_BASE < SMEM_END && SMEM_END <= DRAM1_BASE,
	       "SMEM outside the gap");
_Static_assert(DRAM1_BASE <= FB_BASE, "framebuffer outside bank 1");
_Static_assert(FB_BASE + FB_SIZE <= UI_LAYER_LOW_BASE, "framebuffer overlaps the layers");
_Static_assert(UI_LAYER_LOW_BASE + UI_LAYER_SIZE <= SCREENSHOT_LOW_BASE,
	       "layers overlap the screenshot");
_Static_assert(SCREENSHOT_LOW_BASE + SCREENSHOT_SIZE <= HOLE_8009_BASE,
	       "screenshot overlaps the APQ8009W's hole");
_Static_assert(HOLE_8009_END <= UI_HEAP_BASE, "UI heap overlaps the APQ8009W's hole");
_Static_assert(HOLE_8009_BASE <= SMEM_8009_BASE && SMEM_8009_END <= HOLE_8009_END,
	       "APQ8009W SMEM outside its hole");
_Static_assert(UI_HEAP_BASE <= WCNSS_8009_BASE && WCNSS_8009_END < UI_HEAP_BASE + UI_HEAP_SIZE,
	       "WCNSS region outside the UI heap");
_Static_assert(UI_HEAP_BASE + UI_HEAP_SIZE <= GPU_MEM_BASE, "UI heap overlaps GPU memory");
_Static_assert(HOLE_8009_END <= HOLE_BELUGA_END && (HOLE_BELUGA_END & 0xfffff) == 0,
	       "beluga's hole not a section past the APQ8009W's");
_Static_assert(HOLE_8009_END <= WCNSS_BELUGA_BASE && WCNSS_BELUGA_END <= HOLE_BELUGA_END &&
		       (WCNSS_BELUGA_BASE & 0xfffff) == 0 && (WCNSS_BELUGA_END & 0xfffff) == 0,
	       "beluga's WCNSS region not sections in its hole");
_Static_assert(HOLE_BELUGA_END <= UI_HEAP_HIGH_BASE &&
		       0x93200000 - PHYS_OFFSET_8009 <= UI_HEAP_HIGH_BASE,
	       "high UI heap overlaps beluga's hole or stock ramoops");
_Static_assert(UI_HEAP_HIGH_BASE + UI_HEAP_SIZE <= STAGE_BASE, "high UI heap overlaps the staging");
_Static_assert(FB_BASE + FB_429_SIZE <= HOLE_429_BASE, "framebuffer overlaps the SDA429W's hole");
_Static_assert(RAMOOPS_429_PHYS - PHYS_OFFSET_8009 == HOLE_429_BASE &&
		       HOLE_429_BASE + 0x100000 <= SMEM_429_BASE && SMEM_429_END <= HOLE_429_END,
	       "SDA429W log or SMEM outside its hole");
_Static_assert(HOLE_429_END <= UI_LAYER_429_BASE &&
		       UI_LAYER_429_BASE + UI_LAYER_SIZE <= SCREENSHOT_429_BASE &&
		       SCREENSHOT_429_BASE + SCREENSHOT_SIZE <= UI_HEAP_HIGH_BASE,
	       "SDA429W layers or screenshot overlap");
_Static_assert(STAGE_BASE + STAGE_SIZE <= GPU_MEM_BASE, "staging overlaps GPU memory");
_Static_assert(GPU_MEM_BASE + GPU_MEM_SIZE <= RAMOOPS_BASE, "GPU memory overlaps ramoops");
_Static_assert(RAMOOPS_BASE + RAMOOPS_SIZE <= DRAM_END, "ramoops outside DRAM");
_Static_assert((RAMOOPS_BASE & ~0xfffff) == ((RAMOOPS_BASE + RAMOOPS_SIZE - 1) & ~0xfffff),
	       "ramoops not in one section");
_Static_assert(RAMOOPS_8009_PHYS - PHYS_OFFSET_8009 + 0x100000 == DRAM_END,
	       "APQ8009W ramoops not at the top of DRAM");
_Static_assert(RAMOOPS_BASE + RAMOOPS_SIZE <= QSEE_MEM_BASE &&
		       QSEE_MEM_BASE + QSEE_MEM_SIZE <= DRAM_END &&
		       (QSEE_MEM_BASE & 0xfffff) == 0 && (QSEE_MEM_SIZE & 0xfffff) == 0,
	       "secure world's memory not sections above ramoops");
_Static_assert((GPU_MEM_BASE & 0xfffff) == 0 && (GPU_MEM_SIZE & 0xfffff) == 0,
	       "GPU memory not section aligned");
#endif
#endif
