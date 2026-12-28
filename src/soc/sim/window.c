#include "posix.h"
#include <SDL3/SDL.h>
#include "asteroid.h"
#include "input/touch.h"
#include "settings.h"
#include "sim.h"

extern bool sim_motor_on;

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture, *mask;
static bool mouse_down, dirty;
static uint64_t shake_until;

static void make_mask(void)
{
	uint32_t w = sim.width, h = sim.height;
	mask = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC,
				 (int)w, (int)h);
	uint32_t *px = calloc(w * h, 4);
	float cx = (float)w / 2, cy = (float)h / 2, r = (float)(w < h ? w : h) / 2;
	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < w; x++) {
			float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy;
			float d = SDL_sqrtf(dx * dx + dy * dy) - r;
			float a = d < -0.5f ? 0 : d > 0.5f ? 1 : d + 0.5f;
			px[y * w + x] = (uint32_t)(a * 255) << 24 | 0x202020;
		}
	SDL_UpdateTexture(mask, NULL, px, (int)w * 4);
	SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND);
	free(px);
}

bool sim_window_open(void)
{
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		fprintf(stderr, "sim: no window: %s\n", SDL_GetError());
		return false;
	}
	window = SDL_CreateWindow("asteroid-embedded", (int)sim.width * sim.scale,
				  (int)sim.height * sim.scale, 0);
	renderer = window ? SDL_CreateRenderer(window, NULL) : NULL;
	if (!renderer) {
		fprintf(stderr, "sim: no window: %s\n", SDL_GetError());
		return false;
	}
	SDL_SetRenderVSync(renderer, 0);
	texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING,
				    (int)sim.width, (int)sim.height);
	SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
	if (sim.round)
		make_mask();
	dirty = true;
	return true;
}

void sim_window_dirty(void)
{
	dirty = true;
}

static void present(void)
{
	if (!renderer)
		return;
	SDL_SetRenderDrawColor(renderer, 0x20, 0x20, 0x20, 255);
	SDL_RenderClear(renderer);
	float s = (float)sim.scale;
	SDL_FRect dst = { 0, 0, (float)sim.width * s, (float)sim.height * s };
	if (sim_motor_on || SDL_GetTicks() < shake_until) {
		dst.x += (float)((SDL_GetTicks() / 16) % 2 ? 3 : -3);
		if (sim_motor_on)
			shake_until = SDL_GetTicks() + 50;
	}
	bool on, idle;
	unsigned level;
	sim_panel(&on, &idle, &level);
	if (on) {
		SDL_UpdateTexture(texture, NULL, sim_get_frame(), (int)sim.width * 2);
		uint8_t m = (uint8_t)(idle ? 140 : 90 + level * 165 / 255);
		SDL_SetTextureColorMod(texture, m, m, m);
		SDL_RenderTexture(renderer, texture, NULL, &dst);
	} else {
		SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
		SDL_RenderFillRect(renderer, &dst);
	}
	if (mask)
		SDL_RenderTexture(renderer, mask, NULL, &dst);
	SDL_RenderPresent(renderer);
	dirty = false;
}

static void mouse(int kind, float wx, float wy)
{
	int x = (int)(wx / (float)sim.scale), y = (int)(wy / (float)sim.scale);
	x = x < 0 ? 0 : x >= (int)sim.width ? (int)sim.width - 1 : x;
	y = y < 0 ? 0 : y >= (int)sim.height ? (int)sim.height - 1 : y;
	sim_touch(kind, x, y);
}

bool sim_window_pump(void)
{
	bool any = false;
	if (!window)
		return false;
	SDL_Event e;
	while (SDL_PollEvent(&e)) {
		switch (e.type) {
		case SDL_EVENT_QUIT:
			settings_flush();
			exit(0);
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
			if (e.button.button == SDL_BUTTON_LEFT) {
				mouse_down = true;
				mouse(TOUCH_DOWN, e.button.x, e.button.y);
			} else if (e.button.button == SDL_BUTTON_RIGHT) {
				sim_key_power(true);
			}
			any = true;
			break;
		case SDL_EVENT_MOUSE_BUTTON_UP:
			if (e.button.button == SDL_BUTTON_LEFT && mouse_down) {
				mouse_down = false;
				mouse(TOUCH_UP, e.button.x, e.button.y);
			} else if (e.button.button == SDL_BUTTON_RIGHT) {
				sim_key_power(false);
			}
			any = true;
			break;
		case SDL_EVENT_MOUSE_MOTION:
			if (mouse_down) {
				mouse(TOUCH_MOVE, e.motion.x, e.motion.y);
				any = true;
			}
			break;
		case SDL_EVENT_MOUSE_WHEEL:
			sim_crown_turn(e.wheel.integer_y *
				       (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? 1 : -1));
			any = true;
			break;
		case SDL_EVENT_KEY_DOWN:
			if (e.key.key == SDLK_ESCAPE) {
				sim_key_power(true);
			} else if (e.key.key == SDLK_P && !e.key.repeat) {
				char path[512];
				snprintf(path, sizeof path, "%s/shot-%lu.png", sim.state,
					 (unsigned long)time_ms());
				if (sim_png(path))
					fprintf(stderr, "sim: %s\n", path);
			}
			any = true;
			break;
		case SDL_EVENT_KEY_UP:
			if (e.key.key == SDLK_ESCAPE) {
				sim_key_power(false);
				any = true;
			}
			break;
		case SDL_EVENT_WINDOW_EXPOSED:
			dirty = true;
			break;
		}
	}
	if (dirty || sim_motor_on || SDL_GetTicks() < shake_until + 20)
		present();
	return any;
}

void sim_window_close(void)
{
	if (window) {
		SDL_DestroyWindow(window);
		SDL_Quit();
	}
	window = NULL;
	renderer = NULL;
}
