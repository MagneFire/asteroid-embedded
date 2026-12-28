/* Drawing frames and the state that goes with it. */
#ifndef FRAME_H
#define FRAME_H
#include <stdint.h>
#include <stdbool.h>

struct app_caps;
struct ui_colors;

void frame_init(const struct app_caps *caps, uint32_t start_ms);
void frame_busy(uint32_t now);
/* Awake and drawing at full speed. */
bool frame_is_busy(void);
void frame_touch_dot(int x, int y);
void frame_app_colors(const struct ui_colors *colors);
void frame_on_sleep(void);
void frame_wake(void);
/* Leaves what is on the panel there for a while, for a test picture. */
void frame_hold(uint32_t ms);
void frame_draw(uint32_t now);
/* Without layers: draws the always-on face, the waiting-notification
 * indicator moved by (dx, dy). */
void frame_ambient(int dx, int dy);
/* Awake, after frame_draw: how long the core may wait before the next
 * one, 0 when frame_draw did its own waiting or has more to draw. */
uint32_t frame_get_rest_ms(void);
/* How long the last frame_draw slept with nothing to draw. */
uint32_t frame_get_waited_us(void);
void frame_log(void);
/* Traces the next frames, for frame_trace_report. */
void frame_trace_start(unsigned frames);
void frame_trace_report(void (*say)(const char *fmt, ...));

/* Where the content of damaged layer bands comes from: a scan of their
 * pixels, what was painted, or both, counting where they disagree. */
enum {
	FRAME_BANDS_SCAN,
	FRAME_BANDS_PAINTED,
	FRAME_BANDS_VERIFY
};

void frame_bands(int mode);
int frame_get_bands(void);
/* Keeps the FlatMesh's vertices while the picture stays. */
void frame_mesh_reuse_set_enabled(bool enabled);
bool frame_mesh_reuse_is_enabled(void);
#endif
