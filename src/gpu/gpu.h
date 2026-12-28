#ifndef GPU_H
#define GPU_H
#include <stdint.h>
#include <stdbool.h>

bool gpu_init(void);
bool gpu_selftest(void);
void gpu_suspend(void);
bool gpu_is_ready(void);
bool gpu_can_read_layers(void);
#endif
