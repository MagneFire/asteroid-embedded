#include "asteroid.h"

uint32_t cmu_read_mpll_hz(void)
{
	uint32_t con = readl(CMU_MPLL_CON0);
	uint32_t m = con >> 16 & 0x3ff, p = con >> 8 & 0x3f, s = con & 7;
	return readl(CMU_SRC_TOP1) & BIT(12) && p ?
		       (uint32_t)((uint64_t)XUSBXTI_HZ * m / ((uint64_t)p << s)) :
		       XUSBXTI_HZ;
}

uint32_t cmu_read_mpll_pre_hz(void)
{
	return cmu_read_mpll_hz() / 2 / ((readl(CMU_DIV_TOP) >> 28 & 3) + 1);
}
