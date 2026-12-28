#ifndef SOC_H
#define SOC_H
#include "memmap.h"

#define SOC_SIM 1

#define UI_HEAP_START UI_HEAP_BASE
#define UI_HEAP_END   (UI_HEAP_BASE + UI_HEAP_SIZE)

#define CORE_HZ       1000000u
#define GPIO_COUNT    64
#define PMIC_ADDR_MAX 0u
#define WDT_MAX_MS    60000u

#define RAMOOPS_CONSOLE_BASE RAMOOPS_BASE
#define RAMOOPS_CONSOLE_SIZE 0x10000u
#define RAMOOPS_RECORD_BASE  (RAMOOPS_BASE + RAMOOPS_CONSOLE_SIZE)
#define RAMOOPS_RECORD_SIZE  0x400u
#define RAMOOPS_RECORD_MAX   RAMOOPS_RECORD_SIZE
#define RAMOOPS_STAGE_BASE   (RAMOOPS_RECORD_BASE + RAMOOPS_RECORD_SIZE)

#define SOC_NO_EMMC     1
#define SOC_RESET_WATCH 1

#ifndef __ASSEMBLER__
#include <stdbool.h>
#include <stdint.h>

/* As on the Apollo3, for frame_mcu.c: no faster clock to draw with. */
bool burst_draw_begin(void);
void burst_draw_end(bool fast, uint32_t draw_us);
void burst_leave(void);

#define SIM_USAGE                                                                         \
	"charger on|off | raise | wrist on|off | steps <n> | hr <bpm>|off | battery <%> " \
	"| heading <degrees> | key down|up|press | crown <counts> | state"
void sim_command(const char *args, say_fn say);

void sim_wake(void);
const char *sim_get_state_path(const char *name, char *buf, unsigned size);
#endif
#endif
