#ifndef GAUGE_MAX17050_H
#define GAUGE_MAX17050_H
#include <stdbool.h>
#include <stdint.h>

/* The MAX17050 gauge on its own, for a watch whose PMIC charges the cell:
 * found and its model checked, then looked at again by update. */
bool max17050_probe(void);
void max17050_update(void);
void max17050_host_temp(int decidegrees);
uint32_t max17050_get_soc(void);
uint32_t max17050_read_cell_mv(void);
int32_t max17050_read_cell_ua(void);
int32_t max17050_read_cell_avg_ua(void);
uint16_t max17050_get_last_status(void);
unsigned max17050_get_errors(void);
void max17050_charge_log(bool asleep);
bool gauge_model_load(void);
#endif
