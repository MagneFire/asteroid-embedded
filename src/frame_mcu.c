/* Drawing a frame where there are no layers to compose: the screen on
 * show renders what changed in it straight to the panel (ui_draw), the
 * overlay instead while it is up. A move between screens is a switch. */
#include "asteroid.h"
#include "board/board.h"
#include "app.h"
#include "display/display.h"
#include "display/flatmesh_mcu.h"
#include "ui/ui.h"
#include "ui/stack.h"
#include "power.h"
#include "frame.h"

static bool have_ui, woke, drawn, have_colors;
static struct ui_colors app_colors;
static uint32_t hold_t, frames, draws, draw_us, fast_draws;

void frame_init(const struct app_caps *caps, uint32_t start)
{
	have_ui = caps->ui;
	flatmesh_mcu_init(board->panel.width, board->panel.height);
}

void frame_busy(uint32_t now)
{
}

bool frame_is_busy(void)
{
	return false;
}

void frame_touch_dot(int x, int y)
{
}

void frame_app_colors(const struct ui_colors *c)
{
	have_colors = c != NULL;
	if (c)
		app_colors = *c;
}

void frame_on_sleep(void)
{
}

void frame_wake(void)
{
	woke = true;
}

void frame_hold(uint32_t ms)
{
	hold_t = (time_ms() + ms) | 1;
}

void frame_draw(uint32_t now)
{
	drawn = false;
	if (hold_t) {
		if ((int32_t)(hold_t - now) > 0)
			return;
		hold_t = 0;
	}
	if (have_ui) {
		stack_update(now);
		if (stack_is_moving())
			power_activity(now);
		ui_tick();
		uint32_t t0 = time_us();
		bool modal = ui_is_modal();
		struct backdrop backdrop = { .screen = stack_get_screen(),
					     .modal = modal,
					     .popup = modal && ui_has_popup(),
					     .edges = stack_get_edges(),
					     .pending = stack_is_waiting(),
					     .colors = have_colors && stack_get_panel() ==
									       UI_PANEL_APP ?
							       &app_colors :
							       NULL };
		backdrop.page = stack_get_page(&backdrop.pages, &backdrop.next);
		bool fast = burst_draw_begin();
		drawn = flatmesh_mcu_draw(modal ? UI_PANEL_OVERLAY : stack_get_panel(), &backdrop,
					  display_take_lost());
		uint32_t us = time_us() - t0;
		if (drawn) {
			burst_draw_end(fast, us);
			draws++;
			fast_draws += fast;
			draw_us += us;
		} else {
			burst_leave();
		}
		frames++;
		woke = woke && !drawn;
	}
}

/* A moving screen or a running animation goes on at the 1 ms tick. */
uint32_t frame_get_rest_ms(void)
{
	if (drawn)
		return 0;
	uint32_t now = time_ms();
	if (hold_t)
		return (int32_t)(hold_t - now) > 0 ? hold_t - now : 1;
	if (!have_ui)
		return UINT32_MAX;
	if (stack_is_animating(now))
		return 1;
	uint32_t next = ui_get_next_ms();
	return next ? next : 1;
}

void frame_ambient(int dx, int dy)
{
	struct backdrop b = { .screen = UI_PANEL_FACE,
			      .ambient = true,
			      .pending = stack_is_waiting(),
			      .dx = dx,
			      .dy = dy };
	flatmesh_mcu_draw(UI_PANEL_FACE, &b, display_take_lost());
}

void frame_log(void)
{
	if (frames)
		log_printf("ui: %lu of %lu passes drew, %lu us per draw, %lu at 96 MHz\n", draws,
			   frames, draws ? draw_us / draws : 0, fast_draws);
	frames = draws = draw_us = fast_draws = 0;
}

uint32_t frame_get_waited_us(void)
{
	return 0;
}

void frame_trace_start(unsigned n)
{
	(void)n;
}

void frame_trace_report(void (*say)(const char *fmt, ...))
{
	say("frames: no trace here\n");
}
