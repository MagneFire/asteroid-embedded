#include "asteroid.h"

uint32_t cmu_mpll_pre_hz(void)
{
	uint32_t con = readl(CMU_MPLL_CON0), div = readl(CMU_DIV_TOP);
	uint32_t m = con >> 16 & 0x3ff, p = con >> 8 & 0x3f, s = con & 7;
	uint64_t mpll = readl(CMU_SRC_TOP1) & BIT(12) && p ?
				(uint64_t)XUSBXTI_HZ * m / ((uint64_t)p << s) :
				XUSBXTI_HZ;
	return (uint32_t)(mpll / 2 / ((div >> 28 & 3) + 1));
}
