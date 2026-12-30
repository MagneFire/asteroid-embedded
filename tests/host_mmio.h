/* Forced include for host tests of code that drives registers: every
 * register access and barrier goes to the test. */
#define readl  fw_readl
#define writel fw_writel
#define readw  fw_readw
#define writew fw_writew
#define dsb    fw_dsb
#define dmb    fw_dmb
#include "asteroid.h"
#undef readl
#undef writel
#undef readw
#undef writew
#undef dsb
#undef dmb
uint32_t readl(uint32_t a);
void writel(uint32_t v, uint32_t a);
uint16_t readw(uint32_t addr);
void writew(uint16_t value, uint32_t addr);
void dsb(void);
void dmb(void);
