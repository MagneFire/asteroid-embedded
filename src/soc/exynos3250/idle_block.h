#ifndef IDLE_BLOCK_H
#define IDLE_BLOCK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum idle_block {
	BLOCK_CORE1,
	BLOCK_LCD0,
	BLOCK_CAM,
	BLOCK_MFC,
	BLOCK_G3D,
	BLOCK_ISP,
	BLOCK_USB,
	BLOCK_EMMC,
	BLOCK_DMA,
	BLOCK_SPI,
	BLOCK_UART,
	/* For the sleep only. */
	BLOCK_SHORT,
	BLOCK_CABLE,
	BLOCK_PMIC, /* no clock chip to wake it */
	BLOCK_CARD_SUPPLY,
	IDLE_BLOCKS
};

struct idle_state {
	uint32_t core1, lcd0, cam, mfc, g3d, isp;
	uint32_t gate_fsys, gate_peril;
	bool uart_busy, cable, pmic, card_drops;
	uint32_t next_ms;
};

/* The clock chip wakes it on whole seconds. */
#define SLEEP_MIN_MS 3000u

uint32_t idle_blocked(const struct idle_state *state, bool sleep);
void idle_block_names(uint32_t blocked, char *buf, size_t size);
uint32_t sleep_secs(uint32_t next_ms);

/* The same moment on both, so whole seconds do not add up to an error. */
struct sleep_clock {
	bool set;
	uint32_t secs, msecs;
};

void sleep_anchor(struct sleep_clock *anchor, uint32_t now_secs, uint32_t now_ms);
uint32_t sleep_catch_up(const struct sleep_clock *anchor, uint32_t now_secs, uint32_t now_ms);
#endif
