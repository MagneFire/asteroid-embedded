/* The log region is a file, so that it outlasts a restart like a warm
 * reset on a watch. */
#ifndef MEMMAP_H
#define MEMMAP_H
#include <stdint.h>

extern uint8_t *sim_ramoops;
extern uint8_t sim_ui_heap[];

#define RAMOOPS_BASE    ((uintptr_t)sim_ramoops)
#define RAMOOPS_SIZE    0x00010800
#define UI_HEAP_SIZE    0x00080000
#define RAM_SIZE        0x20000000
#define UI_HEAP_BASE    ((uintptr_t)sim_ui_heap)
#define UI_LAYER_BASE   0
#define UI_LAYER_STRIDE 0
#define UI_LAYER_SIZE   0
#endif
