#include <stdio.h>
#include "idle_block.h"

#define BIT_(bit)   (1u << (bit))
#define CORE_ON     3u
#define PD_ON       7u
#define FSYS_PDMA   (BIT_(0) | BIT_(1))
#define FSYS_SDMMC0 BIT_(5)
#define FSYS_USBOTG BIT_(13)
#define PERIL_SPI   (BIT_(16) | BIT_(17))
/* Further apart and the clock chip was set. */
#define CLOCK_SLACK_MS 2000
#define CATCH_UP_MAX   (25 * 3600 * 1000)

uint32_t idle_blocked(const struct idle_state *state, bool sleep)
{
	uint32_t mask = 0;
	mask |= state->core1 & CORE_ON ? BIT_(BLOCK_CORE1) : 0;
	mask |= state->lcd0 & PD_ON ? BIT_(BLOCK_LCD0) : 0;
	mask |= state->cam & PD_ON ? BIT_(BLOCK_CAM) : 0;
	mask |= state->mfc & PD_ON ? BIT_(BLOCK_MFC) : 0;
	mask |= state->g3d & PD_ON ? BIT_(BLOCK_G3D) : 0;
	mask |= state->isp & PD_ON ? BIT_(BLOCK_ISP) : 0;
	mask |= state->gate_fsys & FSYS_USBOTG ? BIT_(BLOCK_USB) : 0;
	mask |= state->gate_fsys & FSYS_SDMMC0 ? BIT_(BLOCK_EMMC) : 0;
	mask |= state->gate_fsys & FSYS_PDMA ? BIT_(BLOCK_DMA) : 0;
	mask |= state->gate_peril & PERIL_SPI ? BIT_(BLOCK_SPI) : 0;
	mask |= state->uart_busy ? BIT_(BLOCK_UART) : 0;
	if (sleep) {
		mask |= state->next_ms < SLEEP_MIN_MS ? BIT_(BLOCK_SHORT) : 0;
		mask |= state->cable ? BIT_(BLOCK_CABLE) : 0;
		mask |= state->pmic ? 0 : BIT_(BLOCK_PMIC);
		mask |= state->card_drops ? BIT_(BLOCK_CARD_SUPPLY) : 0;
	}
	return mask;
}

void idle_block_names(uint32_t blocked, char *buf, size_t size)
{
	static const char *const names[IDLE_BLOCKS] = {
		[BLOCK_CORE1] = "core1",
		[BLOCK_LCD0] = "lcd0",
		[BLOCK_CAM] = "cam",
		[BLOCK_MFC] = "mfc",
		[BLOCK_G3D] = "g3d",
		[BLOCK_ISP] = "isp",
		[BLOCK_USB] = "usb",
		[BLOCK_EMMC] = "emmc",
		[BLOCK_DMA] = "dma",
		[BLOCK_SPI] = "spi",
		[BLOCK_UART] = "uart",
		[BLOCK_SHORT] = "short",
		[BLOCK_CABLE] = "cable",
		[BLOCK_PMIC] = "no-pmic",
		[BLOCK_CARD_SUPPLY] = "card-supply",
	};
	size_t len = 0;
	if (!size)
		return;
	buf[0] = 0;
	for (unsigned i = 0; i < IDLE_BLOCKS && len < size; i++)
		if (blocked & BIT_(i))
			len += (size_t)snprintf(buf + len, size - len, "%s%s", len ? " " : "",
						names[i]);
	if (!len)
		snprintf(buf, size, "nothing");
}

/* The chip's second may be about to turn, so one is kept in hand. */
uint32_t sleep_secs(uint32_t next_ms)
{
	uint32_t secs = next_ms / 1000;
	return secs > 2 ? secs - 1 : 1;
}

static int32_t behind(const struct sleep_clock *anchor, uint32_t now_secs, uint32_t now_ms)
{
	return (int32_t)((now_secs - anchor->secs) * 1000u - (now_ms - anchor->msecs));
}

void sleep_anchor(struct sleep_clock *anchor, uint32_t now_secs, uint32_t now_ms)
{
	int32_t lag = behind(anchor, now_secs, now_ms);
	if (!anchor->set || lag < -CLOCK_SLACK_MS || lag > CLOCK_SLACK_MS)
		*anchor = (struct sleep_clock){ true, now_secs, now_ms };
}

uint32_t sleep_catch_up(const struct sleep_clock *anchor, uint32_t now_secs, uint32_t now_ms)
{
	int32_t lag = behind(anchor, now_secs, now_ms);
	return anchor->set && lag > 0 && lag <= CATCH_UP_MAX ? (uint32_t)lag : 0;
}
