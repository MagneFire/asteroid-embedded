#include "posix.h"
#include <zlib.h>
#include "asteroid.h"
#include "display/display.h"
#include "ui/ui.h"
#include "screenshot/jpeg.h"
#include "screenshot/screenshot.h"
#include "usb/adb.h"
#include "sim.h"

struct fb fb;
bool display_panel_kept;

static uint16_t *frame;
static uint32_t frames, level = 153;
static bool panel_on, idle, lost = true;

bool display_init(void)
{
	fb.width = sim.width;
	fb.height = sim.height;
	fb.stride = sim.width;
	fb.panel_height = sim.height;
	frame = calloc((size_t)sim.width * sim.height, 2);
	panel_on = true;
	if (!sim.headless && !sim_window_open())
		sim.headless = true;
	return true;
}

void sim_panel(bool *on, bool *dim, unsigned *brightness)
{
	*on = panel_on;
	*dim = idle;
	*brightness = level;
}

const uint16_t *sim_get_frame(void)
{
	return frame;
}

static uint32_t rgb888(uint32_t i)
{
	uint16_t p = panel_on ? frame[i] : 0;
	return (uint32_t)((p >> 11) * 255 / 31) << 16 | (uint32_t)((p >> 5 & 63) * 255 / 63) << 8 |
	       (uint32_t)((p & 31) * 255 / 31);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
	uint8_t b[4];
	put32(b, len);
	fwrite(b, 1, 4, f);
	fwrite(type, 1, 4, f);
	if (len)
		fwrite(data, 1, len, f);
	uint32_t crc = (uint32_t)crc32(crc32(0, (const Bytef *)type, 4), data, len);
	put32(b, crc);
	fwrite(b, 1, 4, f);
}

bool sim_png(const char *path)
{
	uint32_t w = sim.width, h = sim.height, row = 1 + w * 3;
	uint8_t *raw = malloc((size_t)row * h);
	uLongf n = compressBound((uLong)row * h);
	uint8_t *packed = malloc(n);
	for (uint32_t y = 0; y < h; y++) {
		uint8_t *r = raw + (size_t)y * row;
		r[0] = 0;
		for (uint32_t x = 0; x < w; x++) {
			uint32_t c = rgb888(y * w + x);
			r[1 + x * 3] = (uint8_t)(c >> 16);
			r[2 + x * 3] = (uint8_t)(c >> 8);
			r[3 + x * 3] = (uint8_t)c;
		}
	}
	compress(packed, &n, raw, (uLong)row * h);
	FILE *f = fopen(path, "wb");
	if (f) {
		uint8_t ihdr[13] = { 0 };
		put32(ihdr, w);
		put32(ihdr + 4, h);
		ihdr[8] = 8;
		ihdr[9] = 2;
		fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
		chunk(f, "IHDR", ihdr, 13);
		chunk(f, "IDAT", packed, (uint32_t)n);
		chunk(f, "IEND", NULL, 0);
		fclose(f);
	}
	free(raw);
	free(packed);
	return f != NULL;
}

void ui_draw_begin(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
}

void ui_draw_line(uint32_t y, uint32_t x, uint32_t w, const uint16_t *rgb565)
{
	if (y >= sim.height || x >= sim.width)
		return;
	if (x + w > sim.width)
		w = sim.width - x;
	memcpy(frame + (size_t)y * sim.width + x, rgb565, w * 2);
}

void ui_draw_end(void)
{
	frames++;
	sim_window_dirty();
}

uint32_t *display_get_backbuffer(void)
{
	return NULL;
}

void display_flip(void)
{
}

void display_set_idle_hook(void (*fn)(void))
{
}

uint32_t display_get_frames(void)
{
	return frames;
}

void display_set_brightness(uint8_t value)
{
	level = value;
	sim_window_dirty();
}

void display_set_backlight_code(uint8_t code)
{
}

void display_sleep(void)
{
	panel_on = false;
	lost = true;
	sim_window_dirty();
}

void display_wake_hidden(void)
{
	panel_on = true;
	sim_window_dirty();
}

void display_show(void)
{
	sim_window_dirty();
}

void display_wake(void)
{
	display_wake_hidden();
	display_show();
}

void display_set_idle(bool enabled)
{
	idle = enabled;
	sim_window_dirty();
}

bool display_rest(void)
{
	return true;
}

void display_active(void)
{
}

bool display_take_lost(void)
{
	if (!panel_on || !lost)
		return false;
	lost = false;
	return true;
}

int dsi_dcs_write(uint8_t cmd, const uint8_t *params, unsigned n)
{
	return -ENODEV;
}

void dsi_low_power(bool on)
{
}

void fbcon_init(void)
{
}

void fbcon_set_overlay(bool on)
{
}

void fbcon_puts(const char *s)
{
}

/* screen.png has the exact pixels, which the JPEG loses. */
void screenshot_to_file(int layer)
{
	uint32_t w = sim.width, h = sim.height;
	uint32_t *xrgb = malloc((size_t)w * h * 4);
	uint32_t size = w * h * 3 + 4096;
	uint8_t *out = malloc(size);
	for (uint32_t i = 0; i < w * h; i++)
		xrgb[i] = rgb888(i);
	struct jpeg j;
	jpeg_begin(&j, xrgb, w, h, w, out, size, 90);
	while (!jpeg_step(&j))
		;
	adb_fs_write("screen.jpg", 0100644, rtc_read(), out, j.len);
	char path[512];
	sim_get_state_path("screen.png", path, sizeof path);
	sim_png(path);
	log_printf("screenshot: %lux%lu jpeg, %lu bytes, and %s\n", w, h, j.len, path);
	free(xrgb);
	free(out);
}

bool screenshot_is_busy(void)
{
	return false;
}

void screenshot_poll(void)
{
}
