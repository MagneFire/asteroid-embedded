#ifndef MDP3_H
#define MDP3_H
#include <stdbool.h>
#include <stdint.h>

void mdp3_splash_size(uint32_t *w, uint32_t *h);
bool mdp3_init(void);
/* Waits for the last kick; false if it timed out. */
bool mdp3_wait(void (*idle)(void), uint32_t *waited_us);
void mdp3_kick(const uint32_t *buf);
uint32_t mdp3_take_vsync_bits(void) __attribute__((warn_unused_result));
/* Clocks, DSI PLL and PHY off with the panel left as it is; true once
 * resting. mdp3_active brings them back. */
bool mdp3_rest(void);
void mdp3_active(void);
/* A display clock's branch on or off, waiting until it is. */
void display_set_clock(uint32_t cbcr, bool enabled);
/* The MDSS power domain on or collapsed, false if it did not get there. */
bool display_set_powered(bool powered) __attribute__((warn_unused_result));
/* Sets fb's sizes and buffers from the panel's size. */
void display_fb_setup(uint32_t width, uint32_t panel_height);
void display_fb_clear(void);

#endif
