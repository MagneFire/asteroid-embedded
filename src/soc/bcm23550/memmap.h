/* The physical memory map: every fixed DRAM region the firmware uses, in
 * one place, checked against each other. The modem keeps the first 30 MiB
 * of DRAM and the secure world 1 MiB below u-boot at the top. u-boot puts
 * a `fastboot boot` image at 0x82008000 and its download buffer from
 * 0x83c00000, so the log only survives downloads under 52 MiB. The MMU
 * table (mmu.c) and the linker script (ld/asteroid.ld.in, preprocessed)
 * are built from these names. */
#ifndef MEMMAP_H
#define MEMMAP_H

#define CP_RAM_BASE  0x80000000 /* the modem's own, up to IPC_BASE */
#define IPC_BASE     0x81b00000 /* shared with the modem, up to DRAM_BASE */
#define IPC_SIZE     0x00300000
#define DRAM_BASE    0x81e00000
#define DRAM_END     0x9d800000 /* the secure world's, then u-boot's */
#define RAM_SIZE     0x20000000 /* from CP_RAM_BASE, the modem's and the top included */
#define RAMOOPS_BASE 0x87000000 /* log and fault record across a warm reset */
#define RAMOOPS_SIZE 0x00020000
#define IMG_BASE     0x88000000
#define IMG_END      0x8a000000
#define DRAM0_END    IMG_END /* the stacks end below this */

#define FB_BASE          0x8a000000 /* two frame buffers */
#define FB_SIZE          0x00100000
#define UI_LAYER_BASE    0x8a100000 /* one RGBA layer per panel */
#define UI_LAYER_STRIDE  0x00100000
#define UI_LAYER_SIZE    0x00700000
#define SCREENSHOT_BASE  0x8a800000 /* layer copy plus JPEG */
#define SCREENSHOT_SIZE  0x00200000
#define GPU_BASE         0x8aa00000 /* V3D lists, tile memory and scratch */
#define GPU_SIZE         0x00100000
#define UI_HEAP_BASE     0x8b000000 /* the Slint heap */
#define UI_HEAP_SIZE     0x04000000
#define HUB_SCRATCH_BASE 0x8f000000 /* EM7180 kernel inflate scratch */
#define HUB_SCRATCH_SIZE 0x02000000
#define STAGE_BASE       0x91000000 /* a pushed boot image and the one it replaces */
#define STAGE_SIZE       0x02000000

#if !defined(LINKER_SCRIPT) && !defined(__ASSEMBLER__)
_Static_assert(CP_RAM_BASE < IPC_BASE, "modem RAM not below the IPC window");
_Static_assert(IPC_BASE + IPC_SIZE == DRAM_BASE, "IPC window not below DRAM");
_Static_assert(DRAM_BASE <= RAMOOPS_BASE, "ramoops below DRAM");
_Static_assert(RAMOOPS_BASE + RAMOOPS_SIZE <= IMG_BASE, "ramoops overlaps the image");
_Static_assert((RAMOOPS_BASE & ~0xfffff) == ((RAMOOPS_BASE + RAMOOPS_SIZE - 1) & ~0xfffff),
	       "ramoops not in one section");
_Static_assert(IMG_END <= FB_BASE && FB_BASE + FB_SIZE <= UI_LAYER_BASE, "framebuffer overlaps");
_Static_assert(UI_LAYER_BASE + UI_LAYER_SIZE <= SCREENSHOT_BASE, "layers overlap the screenshot");
_Static_assert(SCREENSHOT_BASE + SCREENSHOT_SIZE <= GPU_BASE, "screenshot overlaps the GPU memory");
_Static_assert(GPU_BASE + GPU_SIZE <= UI_HEAP_BASE, "GPU memory overlaps the UI heap");
/* The V3D takes physical addresses of 32 bits but the vendor keeps its binner memory, frame
 * buffers and textures in one 256 MiB segment, so these do too. */
_Static_assert(IMG_BASE >> 28 == FB_BASE >> 28 &&
		       FB_BASE >> 28 == (UI_LAYER_BASE + UI_LAYER_SIZE - 1) >> 28 &&
		       FB_BASE >> 28 == GPU_BASE >> 28 &&
		       FB_BASE >> 28 == (GPU_BASE + GPU_SIZE - 1) >> 28,
	       "V3D memory not in one 256 MiB segment");
_Static_assert(UI_HEAP_BASE + UI_HEAP_SIZE <= HUB_SCRATCH_BASE, "UI heap overlaps the hub scratch");
_Static_assert(HUB_SCRATCH_BASE + HUB_SCRATCH_SIZE <= STAGE_BASE,
	       "hub scratch overlaps the staging");
_Static_assert(STAGE_BASE + STAGE_SIZE <= DRAM_END, "staging outside DRAM");
#endif
#endif
