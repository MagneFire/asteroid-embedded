/* The Adreno 504's command ring and the memory it shares with the drawing. */
#ifndef A5XX_RING_H
#define A5XX_RING_H
#include "asteroid.h"

#define RB_DBG_ECO_CNTL  0x0cc4
#define RB_MODE_CNTL     0x0cc6
#define VPC_DBG_ECO_CNTL 0x0e60
#define TPL1_MODE_CNTL   0x0f02

#define RB_DP2_CLOCK_GATE_OFF BIT(9)
#define VPC_FLAT_OPT_OFF      BIT(10)
#define VPC_LMLOADKILL_OFF    BIT(23)

#define RING_AT          0x00000
#define RING_WORDS       8192
#define RING_WORDS_LOG2  13
#define PM4_AT           0x10000
#define PFP_AT           0x18000
#define UCODE_SIZE       0x8000
#define SCRATCH_AT       0x20000
#define SCRATCH_READ_PTR (SCRATCH_AT + 0x00)
#define SCRATCH_VALUE    (SCRATCH_AT + 0x40)
#define SCRATCH_FENCE    (SCRATCH_AT + 0x80)
#define SCRATCH_FLUSHED  (SCRATCH_AT + 0xc0)
#define SHADERS_AT       0x21000
#define SHADER_SPACING   0x1000
#define A5XX_MEMORY_SIZE 0x30000

struct a5xx_reg {
	uint16_t reg;
	uint32_t value;
};

volatile uint32_t *a5xx_memory(uint32_t offset);
uint32_t a5xx_address(uint32_t offset);

uint32_t a5xx_packet4(uint32_t reg, uint32_t count);
uint32_t a5xx_packet7(uint32_t opcode, uint32_t count);
void a5xx_emit(uint32_t value);
void a5xx_emit_reg(uint32_t reg, uint32_t value);
void a5xx_emit_address(uint32_t offset);
void a5xx_ring_reserve(uint32_t count);
void a5xx_ring_kick(void);
bool a5xx_fence_wait(uint32_t value);
#endif
