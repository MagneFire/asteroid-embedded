#ifndef DSIM_H
#define DSIM_H
#include <stdbool.h>
#include <stdint.h>

bool dsim_start(void);
void dsim_stop(void);
void dsim_hs(bool on);
void dsim_cmd_lp(bool on);
void dsim_frame_begin(void);
bool dsim_frame_sent(uint32_t timeout_us);
int dsim_write(const uint8_t *data, unsigned len);
int dsim_read(uint8_t cmd, uint8_t *buf, unsigned len);
#endif
