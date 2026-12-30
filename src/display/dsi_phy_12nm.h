/* The SDA429W's 12 nm DSI PHY with its PLL. */
#ifndef DSI_PHY_12NM_H
#define DSI_PHY_12NM_H
#include <stdbool.h>

/* Keeps the PHY's and the PLL's settings for dsi_phy_12nm_restore, with the
 * PLL still running. False if they do not read back. */
bool dsi_phy_12nm_save(void);
void dsi_phy_12nm_restore(void);
/* The high speed drivers, off before the byte clock stops and on again once
 * it runs. */
void dsi_phy_12nm_disable_drivers(void);
void dsi_phy_12nm_enable_drivers(void);
void dsi_phy_12nm_stop_pll(void);
/* 0 or -ETIMEDOUT without a lock. */
int dsi_phy_12nm_start_pll(void) __attribute__((warn_unused_result));

#endif
