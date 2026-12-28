#ifndef CPU_OPP_H
#define CPU_OPP_H
#include <stdbool.h>
#include <stdint.h>

#define CPU_OPPS   10u
#define CPU_UV_MAX 1150000u
/* A chip's fuses and the cold add up to 50 mV each. */
#define CPU_MARGIN_UV 100000u
#define CPU_RELOCK_HZ 400000000u /* the core's clock while its PLL locks */

#define APLL_PMS_MASK  0x03ff3f07u
#define DIV_CPU0_MASK  0x77770077u
#define DIV_CPU1_MASK  0x00000777u
#define DIV_CPU0_CORES 0x70000007u /* the two between the PLL and the core */

struct cpu_opp {
	uint16_t mhz;
	uint32_t pms;  /* APLL_CON0 */
	uint32_t div0; /* DIV_CPU0 */
	uint32_t voltage_uv;
};

extern const uint32_t cpu_opp_div1;

const struct cpu_opp *cpu_opp_by_mhz(uint32_t mhz);
const struct cpu_opp *cpu_opp_by_pms(uint32_t con0);
uint32_t apll_calc_hz(uint32_t con0, uint32_t in_hz);
bool cpu_opp_has_same_vco(const struct cpu_opp *first, const struct cpu_opp *second);
uint32_t cpu_opp_calc_uv(const struct cpu_opp *opp, const struct cpu_opp *boot, uint32_t boot_uv);
uint32_t cpu_opp_calc_change_uv(const struct cpu_opp *from, const struct cpu_opp *target,
				const struct cpu_opp *boot, uint32_t boot_uv);
uint32_t cpu_opp_calc_change_div0(const struct cpu_opp *from, const struct cpu_opp *target);

bool buck_calc_sel(uint32_t voltage_uv, uint8_t *sel);
uint32_t buck_calc_uv(uint8_t sel);
#endif
