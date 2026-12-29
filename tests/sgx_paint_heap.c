/* sgx_paint.c with its UI heap in an array of sgx_paint_test.c, which
 * cannot place textures at the address the firmware has it at. */
#include "asteroid.h"
#undef UI_HEAP_BASE
#undef UI_HEAP_SIZE
#define UI_HEAP_BASE ((uintptr_t)ui_heap)
#define UI_HEAP_SIZE sizeof ui_heap
extern uint8_t ui_heap[13 * 17];
#include "gpu/sgx_paint.c"
