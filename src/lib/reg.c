#include "asteroid.h"

bool reg_wait(uint32_t addr, uint32_t mask, uint32_t want, uint32_t timeout_us)
{
	uint32_t start = time_us();
	while ((readl(addr) & mask) != want)
		if (time_us() - start > timeout_us)
			return false;
	return true;
}
