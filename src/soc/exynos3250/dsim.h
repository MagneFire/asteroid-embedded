#ifndef DSIM_H
#define DSIM_H
#include <stdbool.h>
#include <stdint.h>

bool dsim_start(void);
void dsim_stop(void);
void dsim_hs(bool on);
void dsim_cmd_lp(bool on);
int dsim_write(const uint8_t *d, unsigned n);
int dsim_read(uint8_t cmd, uint8_t *buf, unsigned n);
#endif
