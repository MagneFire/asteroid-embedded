#ifndef VC4_H
#define VC4_H
#include <stdint.h>
#include <stdbool.h>
#include "soc.h"

/* Broadcom VideoCore IV 3D (V3D) registers. CT0 is the binner's control list thread, CT1 the
 * renderer's. */
#define V3D_REG(off) (V3D_BASE + (off))
#define V3D_IDENT0   V3D_REG(0x000)
#define V3D_IDENT1   V3D_REG(0x004)
#define V3D_IDENT2   V3D_REG(0x008)
#define V3D_IDENT3   V3D_REG(0x00c)
#define V3D_SCRATCH  V3D_REG(0x010)
#define V3D_L2CACTL  V3D_REG(0x020)
#define V3D_SLCACTL  V3D_REG(0x024)
#define V3D_INTCTL   V3D_REG(0x030)
#define V3D_INTENA   V3D_REG(0x034)
#define V3D_INTDIS   V3D_REG(0x038)
#define V3D_CT0CS    V3D_REG(0x100)
#define V3D_CT1CS    V3D_REG(0x104)
#define V3D_CT0EA    V3D_REG(0x108)
#define V3D_CT1EA    V3D_REG(0x10c)
#define V3D_CT0CA    V3D_REG(0x110)
#define V3D_CT1CA    V3D_REG(0x114)
#define V3D_CT00RA0  V3D_REG(0x118)
#define V3D_CT01RA0  V3D_REG(0x11c)
#define V3D_PCS      V3D_REG(0x130)
#define V3D_BFC      V3D_REG(0x134)
#define V3D_RFC      V3D_REG(0x138)
#define V3D_BPCA     V3D_REG(0x300)
#define V3D_BPCS     V3D_REG(0x304)
#define V3D_BPOA     V3D_REG(0x308)
#define V3D_BPOS     V3D_REG(0x30c)
#define V3D_VPACNTL  V3D_REG(0x500)
#define V3D_VPMBASE  V3D_REG(0x504)
#define V3D_ERRSTAT  V3D_REG(0xf20)

/* "V3D" in the low three bytes of IDENT0; the top byte is the technology version. */
#define V3D_IDENT0_MAGIC 0x00443356u
#define V3D_IDENT0_MASK  0x00ffffffu

#define V3D_L2CACTL_ENA BIT(0)
#define V3D_L2CACTL_DIS BIT(1)
#define V3D_L2CACTL_CLR BIT(2)
#define V3D_SLCACTL_ALL 0x0f0f0f0fu

/* The status of INTCTL: written back, it clears. */
#define V3D_INT_FRDONE  BIT(0) /* the render list is done */
#define V3D_INT_FLDONE  BIT(1) /* the bin list is done */
#define V3D_INT_OUTOMEM BIT(2) /* the binner needs more overflow memory */
#define V3D_INT_SPILL   BIT(3)
#define V3D_INT_ALL     0xfu
#define V3D_INT_ENABLED (V3D_INT_FRDONE | V3D_INT_FLDONE)

#define V3D_CTCS_ERR   BIT(3)
#define V3D_CTCS_RUN   BIT(5)
#define V3D_CTCS_RESET BIT(15)
/* The binner and the renderer, active or busy. */
#define V3D_PCS_BUSY 0xfu

/* The first 1 MiB of the V3D's memory at GPU_BASE, uncached: what the vendor driver and Linux
 * vc4 each allocate per job, laid out once. Offsets from GPU_BASE. The tile memory is 256 bytes
 * aligned, the tile state array 16. */
#define VC4_TSDA_OFF        0x00000u /* tile state data array */
#define VC4_TSDA_SIZE       0x01000u
#define VC4_BCL_OFF         0x01000u /* bin control list */
#define VC4_BCL_SIZE        0x08000u
#define VC4_RCL_OFF         0x09000u /* render control list */
#define VC4_RCL_SIZE        0x02000u
#define VC4_RECORD_OFF      0x0b000u /* shader state records */
#define VC4_RECORD_SIZE     0x01000u
#define VC4_UNIFORM_OFF     0x0c000u
#define VC4_UNIFORM_SIZE    0x01000u
#define VC4_QPU_OFF         0x0d000u /* QPU shader code */
#define VC4_QPU_SIZE        0x03000u
#define VC4_VERTEX_OFF      0x10000u /* NV shader state vertices */
#define VC4_VERTEX_SIZE     0x10000u
#define VC4_TILE_ALLOC_OFF  0x20000u
#define VC4_TILE_ALLOC_SIZE 0x40000u
#define VC4_OVERFLOW_OFF    0x60000u /* binning overflow pool, BPOA and BPOS */
#define VC4_OVERFLOW_SIZE   0x40000u
#define VC4_SCRATCH_OFF     0xa0000u /* the self-test's target, then free */
#define VC4_SCRATCH_SIZE    0x60000u

_Static_assert(VC4_TSDA_OFF + VC4_TSDA_SIZE == VC4_BCL_OFF, "TSDA gap");
_Static_assert(VC4_BCL_OFF + VC4_BCL_SIZE == VC4_RCL_OFF, "BCL gap");
_Static_assert(VC4_RCL_OFF + VC4_RCL_SIZE == VC4_RECORD_OFF, "RCL gap");
_Static_assert(VC4_RECORD_OFF + VC4_RECORD_SIZE == VC4_UNIFORM_OFF, "record gap");
_Static_assert(VC4_UNIFORM_OFF + VC4_UNIFORM_SIZE == VC4_QPU_OFF, "uniform gap");
_Static_assert(VC4_QPU_OFF + VC4_QPU_SIZE == VC4_VERTEX_OFF, "QPU gap");
_Static_assert(VC4_VERTEX_OFF + VC4_VERTEX_SIZE == VC4_TILE_ALLOC_OFF, "vertex gap");
_Static_assert(VC4_TILE_ALLOC_OFF + VC4_TILE_ALLOC_SIZE == VC4_OVERFLOW_OFF, "tile gap");
_Static_assert(VC4_OVERFLOW_OFF + VC4_OVERFLOW_SIZE == VC4_SCRATCH_OFF, "overflow gap");
_Static_assert(VC4_SCRATCH_OFF + VC4_SCRATCH_SIZE == GPU_SIZE, "layout does not fill GPU_SIZE");
_Static_assert(!(VC4_TSDA_OFF & 15) && !(VC4_TILE_ALLOC_OFF & 255) && !(VC4_OVERFLOW_OFF & 255),
	       "V3D memory misaligned");

/* The V3D's memory, as the CPU and as the V3D addresses it. The host tests give it a pool. */
#ifdef HOST_TEST
extern uint8_t *vc4_host_pool;
#define VC4_POOL vc4_host_pool
#else
#define VC4_POOL ((uint8_t *)GPU_BASE)
#endif

static inline void *vc4_ptr(uint32_t off)
{
	return VC4_POOL + off;
}

static inline uint32_t vc4_pa(uint32_t off)
{
	return GPU_BASE + off;
}

/* The control list packets of the V3D (the numbers of Linux's vc4_packet.h). */
enum vc4_packet {
	VC4_PACKET_FLUSH = 4,
	VC4_PACKET_START_TILE_BINNING = 6,
	VC4_PACKET_INCREMENT_SEMAPHORE = 7,
	VC4_PACKET_WAIT_ON_SEMAPHORE = 8,
	VC4_PACKET_BRANCH_TO_SUB_LIST = 17,
	VC4_PACKET_STORE_MS_TILE_BUFFER = 24,
	VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF = 25,
	VC4_PACKET_STORE_TILE_BUFFER_GENERAL = 28,
	VC4_PACKET_GL_ARRAY_PRIMITIVE = 33,
	VC4_PACKET_PRIMITIVE_LIST_FORMAT = 56,
	VC4_PACKET_NV_SHADER_STATE = 65,
	VC4_PACKET_CONFIGURATION_BITS = 96,
	VC4_PACKET_CLIP_WINDOW = 102,
	VC4_PACKET_VIEWPORT_OFFSET = 103,
	VC4_PACKET_TILE_BINNING_MODE_CONFIG = 112,
	VC4_PACKET_TILE_RENDERING_MODE_CONFIG = 113,
	VC4_PACKET_CLEAR_COLORS = 114,
	VC4_PACKET_TILE_COORDINATES = 115
};

#define VC4_TILE_PIXELS            64u
#define VC4_STORE_NONE             0u
#define VC4_CONFIG_LINEAR_RGBA8888 0x0004u
/* The binner starts every tile's list with a block of this many bytes in the tile memory. */
#define VC4_TILE_BLOCK_BYTES 32u

/* Little-endian packet fields, written at *pos and stepped over. */
static inline void vc4_put8(uint8_t **pos, uint32_t value)
{
	*(*pos)++ = (uint8_t)value;
}

static inline void vc4_put16(uint8_t **pos, uint32_t value)
{
	vc4_put8(pos, value);
	vc4_put8(pos, value >> 8);
}

static inline void vc4_put32(uint8_t **pos, uint32_t value)
{
	vc4_put16(pos, value);
	vc4_put16(pos, value >> 16);
}

/* Powers and resets the V3D, reads its identity and leaves it idle and ready for lists. False
 * leaves it gated off. Safe to call again after vc4_suspend. */
bool vc4_init(void);
/* Waits for the V3D to idle, stops it, and gates its clock. A no-op when not ready. Call it
 * before the multimedia island may power down. */
void vc4_suspend(void);
bool vc4_ready(void);
/* Cleans the V3D's L2 and slice caches, which the lists and textures are read through. */
void vc4_flush_caches(void);
/* Runs a bin list on CT0 and a render list on CT1, either empty when its start equals its end
 * (physical addresses), and waits for the last of them. False on a timeout or an error: the V3D
 * is dumped, aborted and reset, and the caller draws the frame some other way. */
bool vc4_submit_cl(uint32_t ct0ca, uint32_t ct0ea, uint32_t ct1ca, uint32_t ct1ea,
		   uint32_t timeout_ms);
/* A render list that clears a width by height linear RGBA8888 target at `target` to `color`, in
 * 64-pixel tiles, written at `out`. Returns its length in bytes. */
uint32_t vc4_build_clear_rcl(uint8_t *out, uint32_t target, uint32_t width, uint32_t height,
			     uint32_t color);
/* The same with every tile running its list from the binner's tile memory at `tile_lists` (a
 * physical address) once the bin list is done, or none when it is 0. */
uint32_t vc4_build_rcl(uint8_t *out, uint32_t target, uint32_t width, uint32_t height,
		       uint32_t color, uint32_t tile_lists);
/* Clears a target in scratch to a known colour and reads it back. */
bool vc4_clear_selftest(void);
#endif
