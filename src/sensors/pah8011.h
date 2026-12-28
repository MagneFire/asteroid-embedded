#ifndef PAH8011_H
#define PAH8011_H
#include <stdbool.h>
#include <stdint.h>
#include "asteroid.h"

void pah8011_init(void);
bool pah8011_is_present(void);
void pah8011_set_enabled(bool enabled);
uint32_t pah8011_get_rate(uint8_t *status, unsigned *readings);
/* Its own skin detection while on: 1 skin, 0 none, -1 off or not read yet. */
int pah8011_get_contact(void);
void pah8011_poll(void);
bool pah8011_can_power_collapse(void);
void pah8011_status(say_fn say);
#endif
