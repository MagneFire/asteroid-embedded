/* The slowest chips' voltages, without CPU_MARGIN_UV. */
#include <stddef.h>
#include "cpu_opp.h"

#define PMS(m, p, s)                ((m) << 16 | (p) << 8 | (s))
#define DIV0(corem, atb, dbg, apll) ((corem) << 4 | (atb) << 16 | (dbg) << 20 | (apll) << 24)

#define BUCK_MIN_UV  400000u
#define BUCK_STEP_UV 6250u

static const struct cpu_opp cpu_opps[CPU_OPPS] = {
	{ 1000, PMS(250, 3, 1), DIV0(1, 4, 7, 1), 1150000 },
	{ 900, PMS(300, 4, 1), DIV0(1, 3, 7, 1), 1112500 },
	{ 800, PMS(200, 3, 1), DIV0(1, 3, 7, 1), 1075000 },
	{ 700, PMS(175, 3, 1), DIV0(1, 3, 7, 1), 1037500 },
	{ 600, PMS(400, 4, 2), DIV0(1, 3, 7, 1), 1000000 },
	{ 500, PMS(250, 3, 2), DIV0(1, 3, 7, 1), 962500 },
	{ 400, PMS(200, 3, 2), DIV0(1, 3, 7, 1), 925000 },
	{ 300, PMS(400, 4, 3), DIV0(1, 3, 5, 1), 887500 },
	{ 200, PMS(200, 3, 3), DIV0(1, 3, 3, 1), 850000 },
	{ 100, PMS(200, 3, 4), DIV0(1, 1, 1, 1), 850000 },
};

const uint32_t cpu_opp_div1 = 7u << 4 | 7u;

const struct cpu_opp *cpu_opp_by_mhz(uint32_t mhz)
{
	for (unsigned i = 0; i < CPU_OPPS; i++)
		if (cpu_opps[i].mhz == mhz)
			return &cpu_opps[i];
	return NULL;
}

const struct cpu_opp *cpu_opp_by_pms(uint32_t con0)
{
	for (unsigned i = 0; i < CPU_OPPS; i++)
		if (cpu_opps[i].pms == (con0 & APLL_PMS_MASK))
			return &cpu_opps[i];
	return NULL;
}

uint32_t apll_calc_hz(uint32_t con0, uint32_t in_hz)
{
	uint32_t m = con0 >> 16 & 0x3ff, p = con0 >> 8 & 0x3f, s = con0 & 7;
	return p ? (uint32_t)((uint64_t)in_hz * m / ((uint64_t)p << s)) : 0;
}

bool cpu_opp_has_same_vco(const struct cpu_opp *first, const struct cpu_opp *second)
{
	return first->pms >> 8 == second->pms >> 8;
}

uint32_t cpu_opp_calc_uv(const struct cpu_opp *opp, const struct cpu_opp *boot, uint32_t boot_uv)
{
	uint32_t opp_uv = opp->voltage_uv + CPU_MARGIN_UV;
	return opp->mhz >= boot->mhz || opp_uv > boot_uv ? boot_uv : opp_uv;
}

uint32_t cpu_opp_calc_change_uv(const struct cpu_opp *from, const struct cpu_opp *target,
				const struct cpu_opp *boot, uint32_t boot_uv)
{
	uint32_t from_uv = cpu_opp_calc_uv(from, boot, boot_uv),
		 target_uv = cpu_opp_calc_uv(target, boot, boot_uv);
	uint32_t highest_uv = from_uv > target_uv ? from_uv : target_uv;
	if (!cpu_opp_has_same_vco(from, target)) {
		uint32_t relock =
			cpu_opp_calc_uv(cpu_opp_by_mhz(CPU_RELOCK_HZ / 1000000), boot, boot_uv);
		highest_uv = relock > highest_uv ? relock : highest_uv;
	}
	return highest_uv;
}

static uint32_t larger(uint32_t a, uint32_t b)
{
	uint32_t div = 0;
	for (unsigned sh = 0; sh < 32; sh += 4) {
		uint32_t x = a & 0xfu << sh, y = b & 0xfu << sh;
		div |= x > y ? x : y;
	}
	return div;
}

uint32_t cpu_opp_calc_change_div0(const struct cpu_opp *from, const struct cpu_opp *target)
{
	uint32_t div = larger(from->div0, target->div0);
	if (!cpu_opp_has_same_vco(from, target))
		div = larger(div, cpu_opp_by_mhz(CPU_RELOCK_HZ / 1000000)->div0);
	return div;
}

bool buck_calc_sel(uint32_t voltage_uv, uint8_t *sel)
{
	if (voltage_uv < BUCK_MIN_UV || voltage_uv > CPU_UV_MAX)
		return false;
	*sel = (uint8_t)((voltage_uv - BUCK_MIN_UV + BUCK_STEP_UV - 1) / BUCK_STEP_UV);
	return true;
}

uint32_t buck_calc_uv(uint8_t sel)
{
	return BUCK_MIN_UV + sel * BUCK_STEP_UV;
}
