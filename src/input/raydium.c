#include <string.h>
#include "raydium.h"

#define PALM_ON 1

static uint16_t le16(const uint8_t *b)
{
	return (uint16_t)(b[0] | b[1] << 8);
}

unsigned raydium_points_len(const uint8_t *status)
{
	return status[1] <= RAYDIUM_MAX_POINTS ? status[1] * RAYDIUM_POINT_LEN : 0;
}

void raydium_parse(const uint8_t *status, const uint8_t *points, uint8_t palm,
		   struct raydium_report *r)
{
	memset(r, 0, sizeof *r);
	r->palm = palm == PALM_ON;
	r->fresh = status[0] != 0;
	if (!r->fresh)
		return;
	if (status[1] > RAYDIUM_MAX_POINTS) {
		r->bad = true;
		return;
	}
	for (unsigned i = 0; i < status[1]; i++) {
		const uint8_t *p = points + i * RAYDIUM_POINT_LEN;
		r->points[r->count++] = (struct raydium_point){ p[0],        le16(p + 1),
								le16(p + 3), le16(p + 5),
								le16(p + 7), le16(p + 9) };
	}
}

const struct raydium_point *raydium_follow(const struct raydium_report *r, int id)
{
	for (unsigned i = 0; i < r->count; i++)
		if (id < 0 || r->points[i].id == id)
			return &r->points[i];
	return NULL;
}

int raydium_scale(unsigned v, unsigned span, unsigned size)
{
	int s = (int)(v * size / span);
	return s >= (int)size ? (int)size - 1 : s;
}

void raydium_page(uint8_t page, uint8_t *out)
{
	out[0] = RAYDIUM_REG_PAGE;
	out[1] = page;
}

void raydium_pda_addr(uint32_t addr, uint8_t mode, uint8_t *out)
{
	out[0] = (uint8_t)(addr >> 8);
	out[1] = (uint8_t)(addr >> 16);
	out[2] = (uint8_t)(addr >> 24);
	out[3] = mode;
}

void raydium_pda_cfg(uint32_t addr, uint8_t mode, uint8_t *out)
{
	out[0] = RAYDIUM_REG_PDA_CFG;
	raydium_pda_addr(addr, mode, out + 1);
}

uint32_t raydium_fw_version(const uint8_t *buf)
{
	return (uint32_t)buf[0] << 24 | (uint32_t)buf[1] << 16 | (uint32_t)buf[2] << 8 | buf[3];
}

bool raydium_wake_irq(struct raydium_wake *w, uint32_t now)
{
	bool tap = !w->interrupts || now - w->last >= RAYDIUM_TAP_QUIET_MS;
	w->interrupts++;
	w->last = now;
	if (tap)
		w->taps++;
	return tap;
}
