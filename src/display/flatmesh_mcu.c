/* The Cortex-M build's backdrop (flatmesh_mcu.h). The mesh is the one
 * flatmesh.c draws at time 0, baked into flatmesh_mcu_data.h by
 * tools/ui-mcu/flatmesh.py. From one corner of the mesh down to the
 * next, every line crosses the same edges in the same order, so these
 * are only looked up at the corners. */
/* The mesh is a third of a whole draw: -O2 takes 5 % more off it. */
#pragma GCC optimize("O2")
#include <stddef.h>
#include "flatmesh_mcu.h"
#include "ui/ui.h"
#include "flatmesh_mcu_data.h"

#define CENTER 0x888888u
#define OUTER  0x000000u
/* The view as the stack has it at rest beside the watchface: 5 % of the
 * screen over and 40 % darker, in 1/256. */
#define MOVE_PERCENT 5
#define DIMMED       154
/* Under the notification pop-up, as its #000000cc leaves it. */
#define POPUP_SHADE 51
#define IND_LOW_W   7.2f
#define IND_HIGH_W  12.0f
#define IND_LOW_A   0.6f
#define IND_HIGH_A  0.8f
#define IND_FAR     12
/* The strip's dots, as qml-asteroid's PageDot in asteroid-weather: discs
 * 3 % of the screen wide, 3.75 % up, a quarter of a disc apart, the
 * page on show at full opacity and the others at half. */
#define DOTS     16
#define DOT_W    3.0f
#define DOT_UP   3.75f
#define DOT_A    0.5f
#define DOT_ON_A 1.0f

typedef uint32_t __attribute__((may_alias)) word;

static int screen_w, screen_h;
/* Corners in 1/16 px. */
static int16_t corners[FLATMESH_MCU_POINTS][2];

static uint16_t colors[FLATMESH_MCU_TRIANGLES], outer;
static struct view mixed;

/* x at the last line, less a pixel's centre, and its change per line, in
 * 1/65536 of 1/16 px, and the colour right of the edge. */
struct edge {
	int32_t x, step;
	uint16_t color;
};

static struct edge edges[2 * FLATMESH_MCU_CROSSING];
static unsigned n_edges;
static int band_first, band_end, last_y;

static struct view {
	bool mesh;
	int dx, dy;
	unsigned shade;
	uint32_t center, outer;
} view;

struct ind {
	float x, y, w, alpha;
	bool round;
};
static struct ind inds[4 + DOTS];
static unsigned n_inds;

/* x in 1/65536 of 1/16 px per 1/16 px down the edge from a to b. */
static int32_t slope(const int16_t *a, const int16_t *b)
{
	return b[1] > a[1] ? (b[0] - a[0]) * 65536 / (b[1] - a[1]) : 0;
}

void flatmesh_mcu_init(uint32_t width, uint32_t height)
{
	screen_w = (int)width;
	screen_h = (int)height;
	for (int i = 0; i < FLATMESH_MCU_POINTS; i++) {
		corners[i][0] = (int16_t)(flatmesh_mcu_points[i][0] * screen_w * 16 / 8192);
		corners[i][1] = (int16_t)(flatmesh_mcu_points[i][1] * screen_h * 16 / 8192);
	}
	band_first = band_end = 0;
}

static uint32_t rgb(struct ui_rgb c)
{
	return (uint32_t)c.r << 16 | (uint32_t)c.g << 8 | c.b;
}

/* RGB565 of 0xRRGGBB times shade/256; a grey keeps green at red's and
 * blue's depth, or neighbouring shades of it would differ in hue. */
static uint16_t rgb565(uint32_t c, unsigned shade)
{
	unsigned r = (c >> 16 & 0xff) * shade >> 8, g = (c >> 8 & 0xff) * shade >> 8,
		 b = (c & 0xff) * shade >> 8;
	unsigned g6 = r == g && g == b ? (r >> 3) << 1 | r >> 7 : g >> 2;
	return (uint16_t)((r >> 3) << 11 | g6 << 5 | b >> 3);
}

static void mix(const struct view *v)
{
	for (int t = 0; t < FLATMESH_MCU_TRIANGLES; t++) {
		unsigned s = flatmesh_mcu_triangles[t][3], c = 0;
		for (int k = 0; k < 24; k += 8)
			c |= ((v->center >> k & 0xff) * s + (v->outer >> k & 0xff) * (255 - s) +
			      127) / 255
			     << k;
		colors[t] = rgb565(c, v->shade);
	}
	outer = rgb565(v->outer, v->shade);
}

static void fill(uint16_t *p, int n, uint16_t c)
{
	if (n > 0 && ((uintptr_t)p & 2)) {
		*p++ = c;
		n--;
	}
	word *q = (word *)p, cc = c * 0x10001u;
	for (; n >= 8; n -= 8, q += 4)
		q[0] = q[1] = q[2] = q[3] = cc;
	for (; n >= 2; n -= 2)
		*q++ = cc;
	if (n)
		*(uint16_t *)q = c;
}

static void find_edges(int y)
{
	struct run {
		/* Its two edges from top to bottom, the left one first. */
		const int16_t *edge[2][2];
		uint16_t color;
	} runs[FLATMESH_MCU_CROSSING];

	/* By their middle halfway down, with the index in the low byte. */
	int32_t order[FLATMESH_MCU_CROSSING];
	int n_runs = 0, top = (y - view.dy) * 16 + 8, end = INT16_MAX;
	for (int i = 0; i < FLATMESH_MCU_POINTS; i++)
		if (corners[i][1] > top && corners[i][1] < end)
			end = corners[i][1];
	for (int i = 0; i < FLATMESH_MCU_TRIANGLES && n_runs < FLATMESH_MCU_CROSSING; i++) {
		const int16_t *high = corners[flatmesh_mcu_triangles[i][0]],
			      *middle = corners[flatmesh_mcu_triangles[i][1]],
			      *low = corners[flatmesh_mcu_triangles[i][2]];
		if (high[1] > top)
			break;
		if (low[1] <= top)
			continue;
		const int16_t *from = middle[1] <= top ? middle : high;
		const int16_t *until = middle[1] <= top ? low : middle;
		int down = top + end;
		int across = 2 * high[0] +
			     (low[0] - high[0]) * (down - 2 * high[1]) / (low[1] - high[1]);
		int other = 2 * from[0] +
			    (until[0] - from[0]) * (down - 2 * from[1]) / (until[1] - from[1]);
		runs[n_runs] =
			across > other ?
				(struct run){ { { from, until }, { high, low } }, colors[i] } :
				(struct run){ { { high, low }, { from, until } }, colors[i] };
		int32_t key = (across + other) * 256 + n_runs;
		int place = n_runs++;
		for (; place && order[place - 1] > key; place--)
			order[place] = order[place - 1];
		order[place] = key;
	}
	n_edges = 0;
	const int16_t *const *last = NULL;
	for (int i = 0; i < n_runs; i++) {
		const struct run *run = &runs[order[i] & 0xff];
		for (int side = 0; side < 2; side++) {
			const int16_t *const *edge = run->edge[side];
			uint16_t color = side ? outer : run->color;
			if (!side && last && last[0] == edge[0] && last[1] == edge[1]) {
				edges[n_edges - 1].color = color;
				continue;
			}
			int32_t along = slope(edge[0], edge[1]);
			edges[n_edges++] = (struct edge){ (edge[0][0] + view.dx * 16 + 7) * 65536 +
								  along * (top - edge[0][1]),
							  (int32_t)((uint32_t)along * 16), color };
			last = edge;
		}
	}
	band_first = y;
	band_end = view.dy + ((end + 7) >> 4);
	last_y = y;
}

static void mesh_line(uint16_t *px, int y, int x0, int w)
{
	if (y < band_first || y >= band_end)
		find_edges(y);
	uint32_t down = (uint32_t)(y - last_y);
	int x = 0;
	uint16_t color = outer;
	last_y = y;
	for (struct edge *edge = edges; edge < edges + n_edges; edge++) {
		edge->x = (int32_t)((uint32_t)edge->x + (uint32_t)edge->step * down);
		int end = (edge->x >> 20) - x0;
		end = end > w ? w : end;
		if (end > x) {
			fill(px + x, end - x, color);
			x = end;
		}
		color = edge->color;
	}
	fill(px + x, w - x, color);
}

void ui_line_under(uint32_t y, uint32_t x, uint32_t w, uint16_t *rgb565)
{
	if (view.mesh)
		mesh_line(rgb565, (int)y, (int)x, (int)w);
	else
		fill(rgb565, (int)w, 0);
}

/* AsteroidOS's indicator: a white square turned 45 degrees, w wide,
 * or a disc w across, its edges smoothed over a pixel, at opacity alpha. */
static void ind_line(uint16_t *px, int y, int x0, int w, const struct ind *d)
{
	float h = d->round ? d->w * 0.5f : d->w * 0.70710678f, dy = (float)y + 0.5f - d->y;
	if (dy < 0)
		dy = -dy;
	if (dy >= h + 0.5f)
		return;
	int from = (int)(d->x - h - 1.0f), to = (int)(d->x + h + 2.0f);
	if (from < x0)
		from = x0;
	if (to > x0 + w)
		to = x0 + w;
	for (int x = from; x < to; x++) {
		float dx = (float)x + 0.5f - d->x;
		float c =
			h + 0.5f -
			(d->round ? __builtin_sqrtf(dx * dx + dy * dy) : (dx < 0 ? -dx : dx) + dy);
		if (c <= 0)
			continue;
		unsigned a = (unsigned)((c > 1 ? 1 : c) * d->alpha * 255.0f + 0.5f), p = px[x - x0];
		unsigned r = p >> 11, g = p >> 5 & 63, b = p & 31;
		r += ((31 - r) * a + 127) / 255;
		g += ((63 - g) * a + 127) / 255;
		b += ((31 - b) * a + 127) / 255;
		px[x - x0] = (uint16_t)(r << 11 | g << 5 | b);
	}
}

void ui_line_over(uint32_t y, uint32_t x, uint32_t w, uint16_t *rgb565)
{
	for (unsigned i = 0; i < n_inds; i++)
		ind_line(rgb565, (int)y, (int)x, (int)w, &inds[i]);
}

static void ind_dirty(const struct ind *d)
{
	int radius = (int)(d->w * 0.70710678f) + 2, x = (int)d->x - radius, y = (int)d->y - radius;
	int x1 = x + 2 * radius, y1 = y + 2 * radius;
	x = x < 0 ? 0 : x;
	y = y < 0 ? 0 : y;
	x1 = x1 > screen_w ? screen_w : x1;
	y1 = y1 > screen_h ? screen_h : y1;
	if (x < x1 && y < y1)
		ui_mark_dirty((uint32_t)x, (uint32_t)y, (uint32_t)(x1 - x), (uint32_t)(y1 - y));
}

static unsigned indicators(const struct backdrop *b, struct ind *out)
{
	unsigned n = 0;
	if (b->ambient) {
		if (b->pending)
			out[n++] = (struct ind){ (float)(IND_FAR + b->dx),
						 (float)(screen_h / 2 + b->dy), IND_HIGH_W,
						 IND_HIGH_A, false };
		return n;
	}
	if (b->modal)
		return 0;
	for (unsigned e = 0; e < 4; e++) {
		if (!(b->edges & 1u << e))
			continue;
		bool kept = e == 0 && b->pending && b->screen == UI_PANEL_FACE;
		float in = kept ? IND_FAR : 0.0f;
		out[n++] = (struct ind){ e == 0 ? in :
					 e == 1 ? (float)screen_w - in :
						  (float)(screen_w / 2),
					 e == 2 ? in :
					 e == 3 ? (float)screen_h - in :
						  (float)(screen_h / 2),
					 kept ? IND_HIGH_W : IND_LOW_W,
					 kept ? IND_HIGH_A : IND_LOW_A, false };
	}
	/* A drag that would turn the page lights its dot, as a ListView's
	 * current item follows the drag. */
	float unit = (float)(screen_w < screen_h ? screen_w : screen_h) / 100, size = DOT_W * unit;
	unsigned lit = b->next >= 0 ? (unsigned)b->next : b->page;
	for (unsigned i = 0; i < b->pages && i < DOTS; i++)
		out[n++] =
			(struct ind){ (float)screen_w / 2 +
					      ((float)i - (float)(b->pages - 1) / 2) * size * 1.25f,
				      (float)screen_h - (DOT_UP * unit + size / 2), size,
				      i == lit ? DOT_ON_A : DOT_A, true };
	return n;
}

bool flatmesh_mcu_draw(unsigned panel, const struct backdrop *b, bool whole)
{
	int move_x = screen_w * MOVE_PERCENT / 100, move_y = screen_h * MOVE_PERCENT / 100;
	unsigned s = b->screen;
	const struct ui_colors *c = b->colors;
	struct view v = { !b->ambient,
			  s == UI_PANEL_LEFT  ? move_x :
			  s == UI_PANEL_RIGHT ? -move_x :
						0,
			  s == UI_PANEL_TOP    ? move_y :
			  s == UI_PANEL_BOTTOM ? -move_y :
						 0,
			  s == UI_PANEL_LEFT || s == UI_PANEL_RIGHT || s == UI_PANEL_TOP ? DIMMED :
											   256,
			  c ? rgb(c->center) : CENTER,
			  c ? rgb(c->outer) : OUTER };
	if (b->popup)
		v.shade = v.shade * POPUP_SHADE / 255;
	bool recolored = v.center != view.center || v.outer != view.outer;
	if (v.mesh && (v.shade != mixed.shade || v.center != mixed.center ||
		       v.outer != mixed.outer || !mixed.mesh)) {
		mix(&v);
		mixed = v;
	}
	if (v.mesh != view.mesh || v.dx != view.dx || v.dy != view.dy || v.shade != view.shade ||
	    recolored) {
		view = v;
		band_end = band_first;
		whole = true;
	}
	struct ind now[4 + DOTS];
	unsigned n = indicators(b, now);
	bool same = n == n_inds;
	for (unsigned i = 0; i < n && same; i++)
		same = now[i].x == inds[i].x && now[i].y == inds[i].y && now[i].w == inds[i].w &&
		       now[i].alpha == inds[i].alpha && now[i].round == inds[i].round;
	if (!same && !whole) {
		for (unsigned i = 0; i < n_inds; i++)
			ind_dirty(&inds[i]);
		for (unsigned i = 0; i < n; i++)
			ind_dirty(&now[i]);
	}
	for (unsigned i = 0; i < n; i++)
		inds[i] = now[i];
	n_inds = n;
	return ui_draw(panel, whole);
}
