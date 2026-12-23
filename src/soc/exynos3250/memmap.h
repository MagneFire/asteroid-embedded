/* S-Boot's log and u-boot's console are at 0x46000000, u-boot's splash at
 * 0x46200000, S-Boot's frame buffer at 0x48000000 and u-boot's fastboot
 * buffer, where the image first runs, ends at FASTBOOT_END. u-boot hides
 * the top 1 MiB and keeps RAMOOPS_BASE across a reset. */
#ifndef MEMMAP_H
#define MEMMAP_H

#define DRAM_BASE    0x40000000
#define DRAM_END     0x5fe00000
#define RAM_SIZE     0x20000000 /* with what u-boot hides at the top */
#define FB_BASE      0x48000000 /* two frame buffers */
#define FB_SIZE      0x00100000
#define FASTBOOT_END 0x51000000
#define IMG_BASE     0x51000000
#define IMG_END      0x53000000
#define DRAM0_END    IMG_END /* the stacks end below this */

#define UI_LAYER_BASE   0x53000000 /* one RGBA layer per panel */
#define UI_LAYER_STRIDE 0x00100000
#define UI_LAYER_SIZE   0x00700000
#define SCREENSHOT_BASE 0x53800000 /* layer copy plus JPEG */
#define SCREENSHOT_SIZE 0x00200000
#define UI_HEAP_BASE    0x54000000 /* the Slint heap */
#define UI_HEAP_SIZE    0x04000000
#define RAMOOPS_BASE    0x58000000 /* log and fault record across a warm reset */
#define RAMOOPS_SIZE    0x00020000
#define STAGE_BASE      0x58100000 /* a pushed boot image and the one it replaces */
#define STAGE_SIZE      0x02000000

#if !defined(LINKER_SCRIPT) && !defined(__ASSEMBLER__)
_Static_assert(FB_BASE + FB_SIZE <= FASTBOOT_END && FASTBOOT_END <= IMG_BASE,
	       "the image overlaps the fastboot buffer");
_Static_assert(IMG_END <= UI_LAYER_BASE, "the image overlaps the layers");
_Static_assert(UI_LAYER_BASE + UI_LAYER_SIZE <= SCREENSHOT_BASE, "layers overlap the screenshot");
_Static_assert(SCREENSHOT_BASE + SCREENSHOT_SIZE <= UI_HEAP_BASE,
	       "screenshot overlaps the UI heap");
_Static_assert(UI_HEAP_BASE + UI_HEAP_SIZE <= RAMOOPS_BASE, "UI heap overlaps ramoops");
_Static_assert(((RAMOOPS_BASE + RAMOOPS_SIZE + 0xfffff) & ~0xfffff) <= STAGE_BASE,
	       "ramoops section overlaps the staging");
_Static_assert(STAGE_BASE + STAGE_SIZE <= DRAM_END, "staging outside DRAM");
_Static_assert((RAMOOPS_BASE & ~0xfffff) == ((RAMOOPS_BASE + RAMOOPS_SIZE - 1) & ~0xfffff),
	       "ramoops not in one section");
#endif
#endif
