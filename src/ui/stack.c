/* Screen stack geometry and gestures. The watchface's origin (face_x, face_y) is
 * the single state the layout follows: at rest it is (0, 0) on the
 * watchface, (screen_w, 0) with the notifications on screen, (-screen_w, 0) for
 * Today, (0, -screen_h) for the launcher and (0, screen_h) for the quick settings; the
 * side screens sit one screen away from the watchface. An open app lies
 * over all of them, sliding in from the right and fading in over
 * APP_FADE_MS when opened; dragged from the top edge, or from the left
 * edge on its first page, it follows the finger, fading, and let go
 * past 15 % of the way from where the drag began to the far edge it
 * closes, from the top onto the watchface and from the left onto the
 * launcher. From the left edge on a later page only
 * that page follows the finger, over the page below (ui_app_peek), and
 * let go past 15 % it goes a page back. Put to sleep, the stack goes
 * back to the watchface but keeps the app for APP_KEEP_MS, so a quick
 * wake returns to it.
 *
 * A build without a launcher has a strip of app pages there instead
 * (ui_get_page): swiped up, the watchface opens the page last shown, and a
 * sideways drag on a page's first level opens the next or previous one
 * on release, wrapping round, if it went past 15 % of the screen or was
 * a flick. Drawing a page takes too long for it to follow the finger.
 * An app with sideways drags of its own pages only from the side edges.
 *
 * Swipes between screens follow AsteroidOS's gesture filter: the
 * average move per touch event decides, taking the drag once it passes
 * 1 % of the screen along one axis (and the finger is LOCK_PX away).
 * The origin then moves with the finger, clamped to the screens that
 * exist in that direction, and a release past half the screen
 * (vertically only while still moving that way) or at more than
 * FLICK_PX per event switches screens, sliding linearly over SLIDE_MS. */
#include "asteroid.h"
#include "display/display.h"
#include "gpu/draw.h"
#include "ui/ui.h"
#include "ui/stack.h"
#include "gpu/paint.h"

#define SWIPE_PX    40
#define LOCK_PX     8
#define FLICK_PX    10.0f
#define SLIDE_MS    100
#define DIM         0.4f
#define FADE_MS     300
#define APP_FADE_MS 100
#define APP_SNAP_MS 200
#define APP_KEEP_MS 5000
static int edge_px, chin;
static float ind_dim;
static bool round_panel;
#define BAND  16
#define BANDS 32
_Static_assert(BAND == PAINT_BAND && BANDS == PAINT_BANDS, "paint.h's bands are not the stack's");

enum {
	IDLE,
	PENDING,
	SCROLL,
	SWIPE,
	PAGE
};

enum {
	LEFT,
	RIGHT,
	UP,
	DOWN
};

static const bool scrolls[UI_PANELS] = { [UI_PANEL_LEFT] = true,
					 [UI_PANEL_RIGHT] = true,
					 [UI_PANEL_APP] = true };
static const bool pages[UI_PANELS] = { [UI_PANEL_BOTTOM] = true, [UI_PANEL_TOP] = true };

static unsigned launcher, n_pages, page;
static int target = -1;
static void (*open_page)(int app);
static const uint32_t *layers;
static uint32_t layer_px;
static int screen_w, screen_h, face_x, face_y, from_x, from_y, off, from_off, peek;
static unsigned screen, gesture;
static bool animating, dragging, horizontal, app_open, app_closing, app_top, peeking, peek_back,
	opening, modal_down;
static uint32_t app_open_t, slept_t;
static int down_x, down_y, prev_x, prev_y, moves, depth;
static uint32_t anim_t, fade_t;
static float fade, speed_x, speed_y;

static struct {
	int x0, x1;
} bands[UI_PANELS][BANDS];

static bool has[UI_PANELS];

static int rest_x(unsigned s)
{
	return s == UI_PANEL_LEFT ? screen_w : s == UI_PANEL_RIGHT ? -screen_w : 0;
}

static int rest_y(unsigned s)
{
	return s == UI_PANEL_BOTTOM ? -screen_h : s == UI_PANEL_TOP ? screen_h : 0;
}

static int clampi(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static int absi(int v)
{
	return v < 0 ? -v : v;
}

void stack_set_edge(int px)
{
	edge_px = px;
}

void stack_set_round(bool round)
{
	round_panel = round;
}

void stack_set_chin(int px)
{
	chin = px;
}

void stack_init(uint32_t width, uint32_t height, const uint32_t *layer_base, uint32_t panel_px)
{
	screen_w = width;
	screen_h = height;
	edge_px = screen_w / 10;
	ind_dim = (float)(screen_w < screen_h ? screen_w : screen_h);
	layers = layer_base;
	layer_px = panel_px;
	for (unsigned p = 0; p < UI_PANELS; p++)
		has[p] = ui_has_panel(p);
	stack_home();
}

void stack_set_pages(void (*open)(int app))
{
	open_page = open;
	for (n_pages = 0; ui_get_page(n_pages, NULL) >= 0;)
		n_pages++;
}

/* Whether the open app is the strip's page, on its first level. */
static bool on_page(bool *sideways)
{
	return n_pages > 1 && app_open && !ui_get_app_depth() &&
	       ui_get_open_app() == ui_get_page(page, sideways);
}

static void close_app(void)
{
	app_open = false;
	ui_set_app(-1);
}

/* The stack stops following the touch, and what it pressed lets go:
 * otherwise the release would still click it. */
static void drop_touch(void)
{
	if (gesture == PENDING || gesture == SCROLL)
		ui_touch(modal_down ? UI_PANEL_OVERLAY :
			 app_open   ? UI_PANEL_APP :
				      screen,
			 UI_TOUCH_UP, -10000, -10000);
	gesture = IDLE;
	target = -1;
}

void stack_home(void)
{
	drop_touch();
	screen = UI_PANEL_FACE;
	face_x = face_y = 0;
	if (peeking)
		ui_app_peek_end(false);
	if (app_open)
		close_app();
	animating = dragging = app_closing = peeking = opening = false;
	fade = 0.0f;
}

void stack_on_sleep(uint32_t now)
{
	bool open = app_open;
	drop_touch();
	app_open = false;
	stack_home();
	app_open = open;
	slept_t = now;
	ui_set_screen(screen);
	ui_slept();
}

void stack_wake(uint32_t now)
{
	if (app_open && now - slept_t >= APP_KEEP_MS)
		close_app();
}

/* The screen an app leaves to: the watchface when closed from the top,
 * the launcher when sent back from the left, if the build has one. */
static void app_under(void)
{
	screen = app_top || !has[UI_PANEL_BOTTOM] ? UI_PANEL_FACE : UI_PANEL_BOTTOM;
	face_x = rest_x(screen);
	face_y = rest_y(screen);
}

/* The app moves back to rest, or (close) away and onto the screen below
 * (app_under); while peeking its top page moves back, or (close) away
 * and a page back. */
static void slide_app(bool close)
{
	from_off = peeking ? peek : off;
	peek_back = close;
	anim_t = time_ms();
	animating = true;
	dragging = false;
	if (peeking)
		return;
	app_closing = close;
	if (close)
		app_under();
}

void stack_open_app(void)
{
	app_open = opening = true;
	app_closing = app_top = false;
	off = screen_w;
	depth = 0;
	app_open_t = time_ms();
	for (unsigned i = 0; i < n_pages; i++)
		if (ui_get_page(i, NULL) == ui_get_open_app())
			page = i;
	stack_indicators();
}

static float app_alpha(void)
{
	uint32_t elapsed_ms = time_ms() - app_open_t;
	float alpha = elapsed_ms >= APP_FADE_MS ? 1.0f : (float)elapsed_ms / APP_FADE_MS,
	      size = app_top ? screen_h : screen_w;
	float covered = (size - 2.0f * off) / size;
	if (opening)
		return alpha;
	return covered < alpha ? (covered > 0.0f ? covered : 0.0f) : alpha;
}

unsigned stack_get_screen(void)
{
	return screen;
}

unsigned stack_get_panel(void)
{
	return app_open ? UI_PANEL_APP : screen;
}

void stack_scroll(int dy, int steps)
{
	unsigned panel = stack_get_panel();
	if (!ui_is_modal() && (scrolls[panel] || (steps && panel == UI_PANEL_TOP)) &&
	    !stack_is_moving() && gesture == IDLE)
		ui_scroll(panel, screen_w / 2, screen_h / 2, dy, steps);
}

unsigned stack_get_page(unsigned *count, int *next)
{
	*count = on_page(NULL) ? n_pages : 0;
	*next = gesture == PAGE ? target : -1;
	return page;
}

bool stack_is_moving(void)
{
	return animating || dragging || opening;
}

bool stack_is_app_still(void)
{
	return app_open && !app_closing && !stack_is_moving() && off == 0 && app_alpha() >= 1.0f;
}

void stack_offset(int *x, int *y)
{
	*x = face_x;
	*y = face_y;
}

static void slide_to(unsigned s)
{
	screen = s;
	from_x = face_x;
	from_y = face_y;
	anim_t = time_ms();
	animating = face_x != rest_x(s) || face_y != rest_y(s);
	dragging = false;
}

static void swipe(int dir)
{
	unsigned s = screen;
	if (screen == UI_PANEL_FACE && dir == UP && n_pages) {
		slide_to(screen);
		open_page(ui_get_page(page, NULL));
		return;
	}
	if (screen == UI_PANEL_FACE)
		s = dir == RIGHT ? UI_PANEL_LEFT :
		    dir == LEFT  ? UI_PANEL_RIGHT :
		    dir == UP    ? UI_PANEL_BOTTOM :
				   UI_PANEL_TOP;
	else if ((screen == UI_PANEL_LEFT && dir == LEFT) ||
		 (screen == UI_PANEL_RIGHT && dir == RIGHT) ||
		 (screen == UI_PANEL_BOTTOM && dir == DOWN) ||
		 (screen == UI_PANEL_TOP && dir == UP))
		s = UI_PANEL_FACE;
	slide_to(has[s] ? s : screen);
}

static void drag(int dx, int dy)
{
	if (horizontal)
		dy = 0;
	else
		dx = 0;
	switch (screen) {
	case UI_PANEL_FACE:
		dx = clampi(dx, has[UI_PANEL_RIGHT] ? -screen_w : 0,
			    has[UI_PANEL_LEFT] ? screen_w : 0);
		dy = clampi(dy, has[UI_PANEL_BOTTOM] || n_pages ? -screen_h : 0,
			    has[UI_PANEL_TOP] ? screen_h : 0);
		break;
	case UI_PANEL_TOP:
		dx = 0;
		dy = clampi(dy, -screen_h, 0);
		break;
	case UI_PANEL_LEFT:
		dx = clampi(dx, -screen_w, 0);
		dy = 0;
		break;
	case UI_PANEL_RIGHT:
		dx = clampi(dx, 0, screen_w);
		dy = 0;
		break;
	default:
		dx = 0;
		dy = clampi(dy, 0, screen_h);
	}
	face_x = rest_x(screen) + dx;
	face_y = rest_y(screen) + dy;
	animating = false;
	dragging = true;
}

void stack_set_launcher(unsigned layout)
{
	launcher = layout;
}

/* Whether a drag on the launcher is its own. The horizontal layouts
 * take sideways drags. The vertical ones take vertical drags, except a
 * drag down from their start, or for the vertical pages from the top
 * edge, which goes back to the watchface. The speed dial takes drags
 * that start on its wheel, but not on its name. */
static bool launcher_scroll(int dx, int dy)
{
	if (launcher == 0 || launcher == 2)
		return absi(dx) > absi(dy);
	if (launcher == 6) {
		if (ui_get_launcher_edges() & 32)
			return false;
		int x = down_x - screen_w / 2, y = down_y - screen_h / 2, r2 = x * x + y * y,
		    lo = screen_w * 24 / 100, hi = screen_w * 47 / 100;
		return r2 > lo * lo && r2 < hi * hi;
	}
	if (absi(dx) > absi(dy))
		return false;
	return !(dy > 0 && ((launcher == 1 && down_y < edge_px) || ui_get_launcher_edges() & 16));
}

static void release(void)
{
	int x = face_x - rest_x(screen), y = face_y - rest_y(screen), d = horizontal ? x : y;
	float v = horizontal ? speed_x : speed_y;
	bool half = absi(d) * 2 > (horizontal ? screen_w : screen_h) &&
		    (horizontal || (d > 0) == (v > 0));
	bool flick = (v > FLICK_PX && d > 0) || (v < -FLICK_PX && d < 0);
	if (half || flick)
		swipe(horizontal ? (x > 0 ? RIGHT : LEFT) : (y < 0 ? UP : DOWN));
	else
		slide_to(screen);
}

static void cancel_press(void)
{
	ui_touch(app_open ? UI_PANEL_APP : screen, UI_TOUCH_UP, -10000, -10000);
}

/* On an open app only a drag that starts at the left edge going right
 * (back) or at the top edge going down (close) moves the app, and a
 * sideways drag on a strip page turns the page; anything else is the
 * app's. */
static void touch_app(int kind, int x, int y, int dx, int dy, bool far)
{
	static bool from_left, from_top, from_side;
	bool sideways, flick;
	switch (kind) {
	case UI_TOUCH_DOWN:
		from_left = x < edge_px;
		from_top = y < edge_px;
		from_side = from_left || x >= screen_w - edge_px;
		ui_touch(UI_PANEL_APP, kind, x, y);
		break;
	case UI_TOUCH_MOVE:
	case UI_TOUCH_UP:
		/* A short flick across a page is a turn, not a tap. */
		flick = dx * dx + dy * dy > LOCK_PX * LOCK_PX &&
			(dx < 0 ? speed_x < -FLICK_PX : speed_x > FLICK_PX);
		if (gesture == PENDING && (far || flick) && absi(dx) > absi(dy) && !app_closing &&
		    on_page(&sideways) && (!sideways || from_side)) {
			gesture = PAGE;
			cancel_press();
		}
		if (gesture == PAGE) {
			bool past = absi(dx) * 100 > screen_w * 15 ||
				    (dx < 0 ? speed_x < -FLICK_PX : speed_x > FLICK_PX);
			unsigned next = (page + (dx < 0 ? 1 : n_pages - 1)) % n_pages;
			target = past && kind == UI_TOUCH_MOVE ? (int)next : -1;
			if (past && kind == UI_TOUCH_UP) {
				page = next;
				open_page(ui_get_page(page, NULL));
			}
			break;
		}
		if (gesture == PENDING && far) {
			bool back = from_left && dx > 0 && absi(dx) > absi(dy),
			     down = from_top && dy > 0 && absi(dy) > absi(dx);
			gesture = back || down ? SWIPE : SCROLL;
			if (gesture == SWIPE) {
				app_top = down;
				opening = false;
				cancel_press();
				if (peeking)
					ui_app_peek_end(false);
				peeking = !down && ui_get_app_depth();
				if (!peeking)
					app_under();
			}
		}
		if (gesture != SWIPE) {
			ui_touch(UI_PANEL_APP, kind, x, y);
			break;
		}
		int d = app_top ? clampi(dy, 0, screen_h) : clampi(dx, 0, screen_w);
		if (peeking)
			ui_app_peek(peek = d);
		else
			off = d;
		animating = false;
		dragging = kind == UI_TOUCH_MOVE;
		if (kind == UI_TOUCH_UP)
			slide_app(d * 100 > (app_top ? screen_h - down_y : screen_w - down_x) * 15);
		break;
	}
}

void stack_touch(int kind, int x, int y, uint32_t now)
{
	int dx = x - down_x, dy = y - down_y;
	bool far = dx * dx + dy * dy > SWIPE_PX * SWIPE_PX;
	if (kind == UI_TOUCH_DOWN)
		modal_down = ui_is_modal();
	if (ui_is_modal() && !modal_down) {
		/* A pop-up came up during the touch: the rest of it is ignored. */
		if (gesture != SWIPE || kind == UI_TOUCH_UP)
			drop_touch();
		return;
	}
	if (ui_is_modal()) {
		if (kind == UI_TOUCH_DOWN) {
			gesture = PENDING;
			down_x = x;
			down_y = y;
		} else if (gesture == PENDING && far) {
			gesture = IDLE;
			ui_touch(UI_PANEL_OVERLAY, UI_TOUCH_UP, -10000, -10000);
			ui_hide_notification();
			ui_hide_low_battery();
			return;
		}
		if (gesture == PENDING)
			ui_touch(UI_PANEL_OVERLAY, kind, x, y);
		if (kind == UI_TOUCH_UP)
			gesture = IDLE;
		return;
	}
	bool scroll = (absi(dy) >= absi(dx) && scrolls[screen]) ||
		      (absi(dx) > absi(dy) && pages[screen]);
	if (screen == UI_PANEL_BOTTOM)
		scroll = launcher_scroll(dx, dy);
	else if (screen == UI_PANEL_LEFT && absi(dx) > absi(dy))
		scroll = !(dx < 0 && ui_get_notes_edges() & 16);
	if (kind == UI_TOUCH_DOWN) {
		moves = 0;
		speed_x = speed_y = 0.0f;
	} else {
		moves++;
		speed_x += ((float)(x - prev_x) - speed_x) / moves;
		speed_y += ((float)(y - prev_y) - speed_y) / moves;
	}
	prev_x = x;
	prev_y = y;
	float lock = screen_w / 100.0f;
	bool locked = (speed_x > lock || speed_x < -lock || speed_y > lock || speed_y < -lock) &&
		      dx * dx + dy * dy > LOCK_PX * LOCK_PX;
	if (app_open) {
		if (kind == UI_TOUCH_DOWN) {
			gesture = PENDING;
			down_x = x;
			down_y = y;
		} else if (gesture == IDLE) {
			return;
		}
		touch_app(kind, x, y, dx, dy, far);
		if (kind == UI_TOUCH_UP)
			gesture = IDLE;
		return;
	}
	switch (kind) {
	case UI_TOUCH_DOWN:
		gesture = PENDING;
		down_x = x;
		down_y = y;
		ui_touch(screen, UI_TOUCH_DOWN, x, y);
		break;
	case UI_TOUCH_MOVE:
		if (gesture == PENDING && locked && !scroll) {
			gesture = SWIPE;
			horizontal = (speed_x < 0 ? -speed_x : speed_x) >=
				     (speed_y < 0 ? -speed_y : speed_y);
			cancel_press();
			drag(dx, dy);
		} else if (gesture == SWIPE) {
			drag(dx, dy);
		} else if (gesture == PENDING || gesture == SCROLL) {
			if (far && scroll)
				gesture = SCROLL;
			ui_touch(screen, UI_TOUCH_MOVE, x, y);
		}
		break;
	case UI_TOUCH_UP:
		stack_indicators();
		if (gesture == SWIPE) {
			drag(dx, dy);
			release();
		} else if (gesture == PENDING && locked && !scroll) {
			cancel_press();
			horizontal = (speed_x < 0 ? -speed_x : speed_x) >=
				     (speed_y < 0 ? -speed_y : speed_y);
			drag(dx, dy);
			release();
		} else if (gesture == PENDING && far && !scroll) {
			cancel_press();
		} else if (gesture == PENDING || gesture == SCROLL) {
			ui_touch(screen, UI_TOUCH_UP, x, y);
		}
		gesture = IDLE;
		break;
	}
}

void stack_update(uint32_t now)
{
	float step = (float)(now - fade_t) / FADE_MS;
	fade_t = now;
	if (ui_is_modal())
		fade = fade + step < 1.0f ? fade + step : 1.0f;
	else
		fade = fade - step > 0.0f ? fade - step : 0.0f;
	static unsigned shown = UI_PANELS;
	if (screen != shown)
		ui_set_screen(shown = screen);
	/* The app's indicators pop out again as it goes a page in or out. */
	if (app_open && ui_get_app_depth() != depth) {
		depth = ui_get_app_depth();
		stack_indicators();
	}
	if (opening) {
		/* The app can open after `now` was read. */
		int32_t elapsed = (int32_t)(now - app_open_t);
		uint32_t elapsed_ms = elapsed > 0 ? (uint32_t)elapsed : 0;
		off = elapsed_ms >= APP_FADE_MS ?
			      0 :
			      screen_w - (int)(screen_w * elapsed_ms / APP_FADE_MS);
		opening = elapsed_ms < APP_FADE_MS;
	}
	if (!animating)
		return;
	int32_t elapsed = (int32_t)(now - anim_t);
	uint32_t elapsed_ms = elapsed > 0 ? (uint32_t)elapsed : 0;
	if (peeking) {
		float remaining = elapsed_ms >= APP_SNAP_MS ?
					  0.0f :
					  1.0f - (float)elapsed_ms / APP_SNAP_MS,
		      progress = 1.0f - remaining * remaining * remaining * remaining * remaining;
		ui_app_peek(peek = from_off +
				   (int)(((peek_back ? screen_w : 0) - from_off) * progress));
		if (elapsed_ms >= APP_SNAP_MS) {
			animating = peeking = false;
			ui_app_peek_end(peek_back);
		}
		return;
	}
	if (app_open) {
		float remaining = elapsed_ms >= APP_SNAP_MS ?
					  0.0f :
					  1.0f - (float)elapsed_ms / APP_SNAP_MS,
		      progress = 1.0f - remaining * remaining * remaining * remaining * remaining;
		int to = app_closing ? (app_top ? screen_h : screen_w) / 2 : 0;
		off = from_off + (int)((to - from_off) * progress);
		if (elapsed_ms >= APP_SNAP_MS) {
			animating = false;
			if (app_closing)
				close_app();
		}
		return;
	}
	if (elapsed_ms >= SLIDE_MS) {
		face_x = rest_x(screen);
		face_y = rest_y(screen);
		animating = false;
		return;
	}
	float progress = (float)elapsed_ms / SLIDE_MS;
	face_x = from_x + (int)((rest_x(screen) - from_x) * progress);
	face_y = from_y + (int)((rest_y(screen) - from_y) * progress);
}

/* Each band of BAND rows keeps the columns that may hold content: what
 * a repaint covering the whole band found, widened by later repaints of
 * part of it. */
void stack_damage(unsigned panel, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
	const uint32_t *px = layers + panel * layer_px;
	for (uint32_t b = y / BAND; b < BANDS && b * BAND < y + h && b * BAND < (uint32_t)screen_h;
	     b++) {
		uint32_t r0 = b * BAND,
			 r1 = r0 + BAND < (uint32_t)screen_h ? r0 + BAND : (uint32_t)screen_h;
		bool whole = x == 0 && w >= (uint32_t)screen_w && y <= r0 && y + h >= r1;
		int x0 = screen_w, x1 = 0;
		for (uint32_t r = r0 > y ? r0 : y; r < r1 && r < y + h; r++) {
			const uint32_t *row = px + r * fb.stride;
			for (uint32_t c = x; c < x + w && (int)c < x0; c++)
				if (row[c]) {
					x0 = c;
					break;
				}
			for (uint32_t c = x + w; c > x && (int)c > x1; c--)
				if (row[c - 1]) {
					x1 = c;
					break;
				}
		}
		if (!whole && bands[panel][b].x0 < bands[panel][b].x1) {
			if (bands[panel][b].x0 < x0)
				x0 = bands[panel][b].x0;
			if (bands[panel][b].x1 > x1)
				x1 = bands[panel][b].x1;
		}
		bands[panel][b].x0 = x0;
		bands[panel][b].x1 = x1;
	}
}

static void scan_band(const uint32_t *px, uint32_t r0, uint32_t r1, uint32_t x, uint32_t y,
		      uint32_t w, uint32_t h, int *x0, int *x1)
{
	for (uint32_t r = r0 > y ? r0 : y; r < r1 && r < y + h; r++) {
		const uint32_t *row = px + r * fb.stride;
		for (uint32_t c = x; c < x + w && (int)c < *x0; c++)
			if (row[c]) {
				*x0 = c;
				break;
			}
		for (uint32_t c = x + w; c > x && (int)c > *x1; c--)
			if (row[c - 1]) {
				*x1 = c;
				break;
			}
	}
}

/* As stack_damage, but each band's content is known from what was
 * painted: its painted columns, and the old ones unless a background
 * replaced all of them; the bands in the scan mask are scanned. With
 * verify every band is scanned and that kept, and the bands whose
 * scanned pixels lie outside what was known are counted; the old
 * columns kept by the scan may be wider than what is there. */
unsigned stack_damage_known(unsigned panel, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
			    const struct paint_bounds *k, bool verify, unsigned *checked)
{
	const uint32_t *px = layers + panel * layer_px;
	unsigned outside = 0;
	for (uint32_t b = y / BAND; b < BANDS && b * BAND < y + h && b * BAND < (uint32_t)screen_h;
	     b++) {
		uint32_t r0 = b * BAND,
			 r1 = r0 + BAND < (uint32_t)screen_h ? r0 + BAND : (uint32_t)screen_h;
		int o0 = bands[panel][b].x0, o1 = bands[panel][b].x1, x0 = screen_w, x1 = 0,
		    s0 = screen_w, s1 = 0;
		if (verify || k->scan >> b & 1) {
			bool whole = x == 0 && w >= (uint32_t)screen_w && y <= r0 && y + h >= r1;
			scan_band(px, r0, r1, x, y, w, h, &x0, &x1);
			s0 = x0;
			s1 = x1;
			if (!whole && o0 < o1) {
				x0 = o0 < x0 ? o0 : x0;
				x1 = o1 > x1 ? o1 : x1;
			}
		}
		if (!(k->scan >> b & 1)) {
			int k0 = k->x0[b], k1 = k->x1[b];
			if (o0 < o1 && !(k->cover_x0[b] <= o0 && k->cover_x1[b] >= o1)) {
				k0 = k0 < k1 && k0 < o0 ? k0 : o0;
				k1 = k0 < k1 && k1 > o1 ? k1 : o1;
			}
			if (verify) {
				static unsigned told;
				bool out = s0 < s1 && (k0 >= k1 || s0 < k0 || s1 > k1);
				if (out && told++ < 8)
					log_printf(
						"bands: panel %u band %lu has %d..%d, known %d..%d (painted %d..%d, cleared %d..%d)\n",
						panel, b, s0, s1, k0, k1, k->x0[b], k->x1[b],
						k->cover_x0[b], k->cover_x1[b]);
				(*checked)++;
				outside += out;
			} else {
				x0 = k0;
				x1 = k1;
			}
		}
		bands[panel][b].x0 = x0;
		bands[panel][b].x1 = x1;
	}
	return outside;
}

bool stack_is_overlay_frozen(void)
{
	return !ui_is_modal() && fade > 0.0f;
}

static void layer(unsigned panel, int x, int y, float alpha)
{
	if (x <= -screen_w || x >= screen_w || y <= -screen_h || y >= screen_h)
		return;
	/* A moved app stays inside its round window, as its background does. */
	if (panel == UI_PANEL_APP && round_panel && (x || y)) {
		gpu_draw_layer_round((uint32_t)(uintptr_t)(layers + panel * layer_px), screen_w,
				     screen_h, fb.stride * 4, x, y, alpha);
		return;
	}
	struct gpu_rect parts[BANDS];
	unsigned n = 0;
	for (int b = 0; b < BANDS && b * BAND < screen_h; b++) {
		int x0 = bands[panel][b].x0, x1 = bands[panel][b].x1;
		if (x0 >= x1)
			continue;
		int r1 = (b + 1) * BAND < screen_h ? (b + 1) * BAND : screen_h;
		if (n && parts[n - 1].x == x0 && parts[n - 1].x + (int)parts[n - 1].width == x1 &&
		    parts[n - 1].y + (int)parts[n - 1].height == b * BAND)
			parts[n - 1].height = r1 - parts[n - 1].y;
		else
			parts[n++] = (struct gpu_rect){ x0, b * BAND, x1 - x0, r1 - b * BAND };
	}
	gpu_draw_layer_parts((uint32_t)(uintptr_t)(layers + panel * layer_px), screen_w, screen_h,
			     fb.stride * 4, x, y, alpha, parts, n);
}

/* Towards the launcher the mesh takes the launcher's colours instead of
 * darkening (stack_get_launcher), except for the turbo list and the three by
 * three grid, which keep the watchface's. */
float stack_get_dim(void)
{
	bool dark = launcher == 4 || launcher == 5;
	float dx = (float)absi(face_x) / screen_w,
	      dy = face_y > 0 || dark ? (float)absi(face_y) / screen_h : 0.0f,
	      d = dx > dy ? dx : dy;
	if (app_open && app_alpha() > d)
		d = app_alpha();
	return d * DIM;
}

float stack_get_launcher(void)
{
	return face_y < 0 ? (float)-face_y / screen_h : 0.0f;
}

/* Edge indicators, AsteroidOS's: a light square turned 45 degrees,
 * centred on the middle of each edge with a screen beyond it, 1.8 % of
 * the shorter side wide at 60 % opacity. Each swipe and each wake they
 * grow to 3 % and 80 % and move 3 % in over 300 ms, then settle back
 * over 400 ms. An open app has them on its left (back) and top (close)
 * edges, moving only 1.2 % in, as it opens and goes a page in or out.
 * While notifications are waiting the left one stays out, on the
 * watchface and on the always-on face. Drawn from a 32 px texture made
 * as they change. */
#define IND_TEX     32
#define IND_LOW_W   0.018f
#define IND_HIGH_W  0.03f
#define IND_LOW_A   0.6f
#define IND_HIGH_A  0.8f
#define IND_FAR     0.03f
#define IND_NEAR    0.012f
#define IND_OUT_MS  300
#define IND_BACK_MS 400

static uint32_t ind_t = 0x80000000u;
static bool pending;

void stack_indicators(void)
{
	ind_t = time_ms();
}

/* Whether anything the stack draws still changes by itself: a slide, a
 * drag, an app opening, the dimming behind a pop-up or the indicators. */
bool stack_is_animating(uint32_t now)
{
	return stack_is_moving() || (fade > 0.0f && fade < 1.0f) ||
	       now - ind_t < IND_OUT_MS + IND_BACK_MS;
}

void stack_set_pending(bool has_pending)
{
	pending = has_pending;
}

/* How far they move in at the peak: less on an app. */
static float ind_far(void)
{
	return (app_open ? IND_NEAR : IND_FAR) * ind_dim;
}

/* How far into the pop-out animation, 0 at rest and 1 at its peak. */
static float ind_phase(void)
{
	uint32_t elapsed_ms = time_ms() - ind_t;
	if (elapsed_ms < IND_OUT_MS)
		return (float)elapsed_ms / IND_OUT_MS;
	if (elapsed_ms < IND_OUT_MS + IND_BACK_MS)
		return 1.0f - (float)(elapsed_ms - IND_OUT_MS) / IND_BACK_MS;
	return 0.0f;
}

static void diamond(uint32_t *tex, unsigned stride, float w, float alpha)
{
	float h = w * 0.70710678f;
	for (int y = 0; y < IND_TEX; y++)
		for (int x = 0; x < IND_TEX; x++) {
			float dx = x + 0.5f - IND_TEX / 2, dy = y + 0.5f - IND_TEX / 2;
			float c = h - ((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy)) + 0.5f;
			uint32_t v = (uint32_t)((c < 0 ? 0 :
						 c > 1 ? 1 :
							 c) *
							alpha * 255.0f +
						0.5f);
			tex[y * stride + x] = v * 0x01010101u;
		}
}

/* Edges to show: left, right, top, bottom as bits 0-3. */
static unsigned ind_edges(void)
{
	if (app_open)
		return on_page(NULL) ? 4 : 1 | 4;
	switch (screen) {
	case UI_PANEL_FACE:
		return 0xf;
	case UI_PANEL_LEFT:
		return ui_get_notes_edges() & 0xf;
	case UI_PANEL_RIGHT:
		return 1;
	case UI_PANEL_BOTTOM:
		return ui_get_launcher_edges() & 0xf;
	case UI_PANEL_TOP:
		return 8;
	}
	return 0;
}

unsigned stack_get_edges(void)
{
	return ind_edges();
}

bool stack_is_waiting(void)
{
	return pending;
}

static void indicators(void)
{
	static uint32_t *tex[2];
	static float shown[2][2];
	if (!tex[0])
		for (int i = 0; i < 2; i++)
			tex[i] = gpu_alloc(IND_TEX * IND_TEX * 4, 64);
	if (!tex[1])
		return;
	unsigned edges = ind_edges();
	if (!edges || fade > 0.0f)
		return;
	float p = ind_phase();
	for (int e = 0; e < 4; e++) {
		if (!(edges & 1u << e))
			continue;
		bool kept = e == 0 && pending && screen == UI_PANEL_FACE;
		float q = kept ? 1.0f : p;
		float w = (IND_LOW_W + (IND_HIGH_W - IND_LOW_W) * q) * ind_dim,
		      a = IND_LOW_A + (IND_HIGH_A - IND_LOW_A) * q;
		float in = kept ? IND_FAR * ind_dim : ind_far() * p;
		int k = kept ? 1 : 0;
		if (shown[k][0] != w || shown[k][1] != a) {
			diamond(tex[k], IND_TEX, w, a);
			shown[k][0] = w;
			shown[k][1] = a;
		}
		int cx = e == 0 ? (int)in : e == 1 ? screen_w - (int)in : screen_w / 2;
		int cy = e == 2 ? (int)in : e == 3 ? screen_h - chin - (int)in : screen_h / 2;
		gpu_draw_layer_at((uint32_t)(uintptr_t)tex[k], IND_TEX, IND_TEX, IND_TEX * 4,
				  cx - IND_TEX / 2, cy - IND_TEX / 2, 1.0f);
	}
}

/* The left indicator on the always-on face, drawn on the CPU into an
 * XRGB8888 buffer, while notifications are waiting, moved by (dx, dy). */
void stack_indicators_cpu(uint32_t *buf, uint32_t stride, int dx, int dy)
{
	static uint32_t tex[IND_TEX * IND_TEX];
	if (!pending)
		return;
	diamond(tex, IND_TEX, IND_HIGH_W * ind_dim, IND_HIGH_A);
	int x0 = (int)(IND_FAR * ind_dim) - IND_TEX / 2 + dx, y0 = screen_h / 2 - IND_TEX / 2 + dy;
	for (int y = 0; y < IND_TEX; y++)
		for (int x = 0; x < IND_TEX; x++) {
			int px = x0 + x;
			if (px < 0)
				continue;
			uint32_t a = tex[y * IND_TEX + x] & 0xff, d = buf[(y0 + y) * stride + px],
				 o = 0;
			for (int s = 0; s < 24; s += 8)
				o |= ((d >> s & 0xff) * (255 - a) / 255 + a) << s;
			buf[(y0 + y) * stride + px] = o;
		}
}

void stack_compose(void (*background)(int x, int y, float alpha))
{
	/* An app is drawn over its own mesh (background), both moved and
	 * faded together over the screens behind. */
	float a = app_open ? app_alpha() : 0.0f;
	if (a < 1.0f) {
		layer(UI_PANEL_LEFT, face_x - screen_w, 0, 1.0f);
		layer(UI_PANEL_RIGHT, face_x + screen_w, 0, 1.0f);
		layer(UI_PANEL_BOTTOM, 0, face_y + screen_h, 1.0f);
		layer(UI_PANEL_TOP, 0, face_y - screen_h, 1.0f);
		layer(UI_PANEL_FACE, face_x, face_y, 1.0f);
	}
	if (app_open) {
		int x = app_top ? 0 : off, y = app_top ? off : 0;
		background(x, y, a);
		layer(UI_PANEL_APP, x, y, a);
	}
	indicators();
	if (fade > 0.0f)
		layer(UI_PANEL_OVERLAY, 0, 0, fade);
}
