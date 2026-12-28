/* SWD bit-banged on two TLMM pins, for the MCU of beluga. */
#ifndef SWD_PHY_H
#define SWD_PHY_H
#include "lib/swd_dp.h"

#define SWD_PHY_KHZ     1000u
#define SWD_PHY_KHZ_MIN 100u
#define SWD_PHY_KHZ_MAX 4000u

/* Takes the pins: SWCLK driven low, SWDIO driven with its pull-up. */
const struct swd_pins *swd_phy_open(unsigned swclk, unsigned swdio);
/* SWDIO back to an input with its pull-up; SWCLK stays driven low, so
 * the MCU never sees a clock edge from a floating line. */
void swd_phy_close(void);
/* The clock, clamped; the rate actually set. */
uint32_t swd_phy_set_khz(uint32_t khz);
uint32_t swd_phy_get_khz(void);
#endif
