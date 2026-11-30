/* Pad control: one word per ball with its function, pull and drive.
 * u-boot has set the pads up for this board, and the words are locked
 * against writes in five groups, each opened by the key and its own
 * register. */
#include "asteroid.h"

#define ACCESS_LOCK(n) (PADCTRL_BASE + 0x780 + 4 * (n))
#define ACCESS_LOCKS   5
#define WR_ACCESS      (PADCTRL_BASE + 0x7f0)
#define PADS_END       0x780

void pad_write(uint32_t off, uint32_t val)
{
	if (off >= PADS_END || (off & 3))
		return;
	uint32_t flags = irq_save();
	for (unsigned n = 0; n < ACCESS_LOCKS; n++) {
		writel(CCU_WR_ACCESS_KEY, WR_ACCESS);
		writel(0, ACCESS_LOCK(n));
	}
	writel(val, PADCTRL_BASE + off);
	irq_restore(flags);
}

uint32_t pad_read(uint32_t off)
{
	return off < PADS_END ? readl(PADCTRL_BASE + (off & ~3u)) : 0;
}
