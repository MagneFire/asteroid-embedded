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
	uint32_t uv;
};

/* Fastest first. */
extern const struct cpu_opp cpu_opps[CPU_OPPS];
extern const uint32_t cpu_opp_div1;

const struct cpu_opp *cpu_opp_by_mhz(uint32_t mhz);
const struct cpu_opp *cpu_opp_by_pms(uint32_t con0);
uint32_t apll_hz(uint32_t con0, uint32_t in_hz);
bool cpu_opp_same_vco(const struct cpu_opp *a, const struct cpu_opp *b);
uint32_t cpu_opp_uv(const struct cpu_opp *o, const struct cpu_opp *boot, uint32_t boot_uv);
uint32_t cpu_opp_change_uv(const struct cpu_opp *from, const struct cpu_opp *to,
			   const struct cpu_opp *boot, uint32_t boot_uv);
uint32_t cpu_opp_change_div0(const struct cpu_opp *from, const struct cpu_opp *to);

bool buck_sel(uint32_t uv, uint8_t *sel);
uint32_t buck_uv(uint8_t sel);
#endif
