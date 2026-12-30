/* The QCC1110's memory as the BG firmware uses it: all of it in the M0's
 * TCM, where the secure world's app writes the image before the start. */
#ifndef MEMMAP_H
#define MEMMAP_H

#define TCM_BASE 0x00000000
#define TCM_END  0x000a0000
/* The boot ROM and the app look for the image's checksum and version
 * here. */
#define IMAGE_INFO_BASE 0x0000ffdc
#define VERSION_BASE    0x0000ffe0
#define VERSION_SIZE    0x00000020
/* Nothing below this can be written once the image runs: a store faults. */
#define RAM_BASE 0x00010100
/* Where the vendor's image has loaded data too. */
#define DATA_BASE  0x00032000
#define STACK_SIZE 0x00002000

/* asteroid.h asks for these of every SoC. */
#define UI_LAYER_BASE   0
#define UI_LAYER_STRIDE 0
#endif
