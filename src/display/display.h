#ifndef DISPLAY_H
#define DISPLAY_H
#include <stdint.h>
#include <stdbool.h>

struct fb {
	uint32_t *buf[2];
	/* height is the round picture, panel_height what the panel shows of
	 * it: less with a flat tire, the rest cut off at the bottom. */
	uint32_t width, height, stride, panel_height;
	unsigned back;
};
extern struct fb fb;

void display_splash_size(uint32_t *w, uint32_t *h);
bool display_init(void);
uint32_t *display_get_backbuffer(void);
void display_flip(void);
/* As display_flip, for a back buffer of which the CPU holds no cache
 * lines. */
void display_flip_untouched(void);
void display_wait_idle(void);
void display_set_idle_hook(void (*fn)(void));
uint32_t display_get_frames(void);
uint32_t display_get_waits(void);
uint32_t display_get_timeouts(void);
/* The panel's TE status bits since the last call, 0 while the display
 * rests; safe from an interrupt. */
uint32_t display_take_vsync_bits(void) __attribute__((warn_unused_result));
void display_set_brightness(uint8_t level);
void display_set_backlight_code(uint8_t code);
/* The brightness last set, as the panel's own code (the RM69090's). */
uint8_t display_get_brightness(void);
void display_sleep(void);
void display_wake(void);
void display_wake_hidden(void);
void display_show(void);
void display_set_idle(bool enabled);
bool display_rest(void);
void display_active(void);
/* Without a frame buffer: true once after the panel lost its picture, as
 * it does when turned off, so that the next draw is of all of it. */
bool display_take_lost(void) __attribute__((warn_unused_result));
/* The application processor takes the panel: it is handed over as the AP
 * expects it, its lines let go of, and nothing here drives it until
 * display_reclaim. */
void display_lend(void);
void display_reclaim(void);
/* Before display_init: the AP has the panel already, so nothing is
 * driven until display_reclaim. */
void display_start_lent(void);
/* Whether the panel is on and out of sleep with the watch's picture. */
bool display_is_showing(void);
#ifdef SOC_DISPLAY_RELEASE
/* The panel goes to a microcontroller for good, over the board's
 * lend_gpio where it has one: once the last frame is out, nothing here
 * drives it any more. */
void display_release(void);
/* Back from a microcontroller that did not take it. */
void display_reclaim_from_mcu(void);
bool display_is_released(void);
#else
static inline bool display_is_released(void)
{
	return false;
}
#endif

int dsi_dcs_write(uint8_t cmd, const uint8_t *params, unsigned len);
/* Commands go out in low power mode while on, as a panel fresh from reset
 * needs them; the bootloader's high speed mode otherwise. */
void dsi_low_power(bool on);
/* The panel keeps its power while the screen is off, for trying out. */
extern bool display_panel_kept;

void fbcon_init(void);
void fbcon_draw(uint32_t *buf);
void fbcon_set_overlay(bool on);
void fbcon_puts(const char *text);
void fbcon_fault(const char *text);
void fbcon_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

void flatmesh_render(uint32_t *buf, uint32_t t_ms);
/* The mesh, and a frame-filling quad in front of it on a square panel. */
#define FLATMESH_GPU_MESH           516
#define FLATMESH_GPU_VERTICES       (FLATMESH_GPU_MESH + 6)
#define FLATMESH_GPU_ROUND_VERTICES (FLATMESH_GPU_VERTICES * 4)
unsigned flatmesh_vertices_gpu(float *out, uint32_t t_ms);
void flatmesh_view(float scale, float dx, float dy, float shade);
void flatmesh_colors(uint32_t center, uint32_t outer);
/* Changes whenever the view or the colours do. */
uint32_t flatmesh_get_look(void);
unsigned flatmesh_vertices_gpu_look(float *out, uint32_t t_ms, uint32_t center, uint32_t outer,
				    float dx, float dy, float alpha);
/* The round window's outline around its centre, for a window 1 across. */
#define FLATMESH_ROUND_SIDES 64
const float (*flatmesh_round_edge(void))[2];

/* One DCS write of a panel command sequence, then a pause. */
struct dcs_step {
	uint8_t cmd, len, delay_ms;
	uint8_t data[48];
};
#endif
