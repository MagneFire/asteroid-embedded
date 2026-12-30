/* Edges keep clear of the pixels' centres, so only interpolated, filtered and
 * blended values may be off by rounding. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "check.h"
#include "gpu/a5xx_draw.h"
#include "gpu/a5xx_ring.h"
#include "a5xx_pictures.h"

#define WIDTH         80
#define HEIGHT        48
#define PITCH_PX      96
#define GUARD_ROWS    4
#define TEXTURE_PX    16
#define TEXTURE_PITCH 64
#define VERTICES_AT   A5XX_MEMORY_SIZE
#define IMAGE_AT      (A5XX_MEMORY_SIZE + 0x2800)
#define GLYPH_AT      (A5XX_MEMORY_SIZE + 0x2c00)
#define WHITE_AT      (A5XX_MEMORY_SIZE + 0x3000)
#define TARGET_AT     (A5XX_MEMORY_SIZE + 0x4000)
#define VERTICES_SIZE (IMAGE_AT - VERTICES_AT)

#define QUAD_X        8
#define QUAD_Y        8
#define FADED_X       40
#define FADE          0.6f
#define SCALED_PX     32
#define GRADIENT_W    56
#define GRADIENT_H    32
#define ROUND_X       40.0f
#define ROUND_Y       24.0f
#define ROUND_HALF    8.0f /* the square between the corners' centres */
#define ROUND_R       7.0f
#define ROUND_QUAD_X  20
#define ROUND_QUAD_Y  4
#define ROUND_QUAD_PX 40

_Static_assert(TARGET_AT + PITCH_PX * 4 * (HEIGHT + GUARD_ROWS) <=
		       A5XX_MEMORY_SIZE + A5XX_PICTURES_SIZE,
	       "the target does not fit");
_Static_assert(PITCH_PX * 4 % 64 == 0 && PITCH_PX * 4 % 256 != 0, "not the pitch to test");

/* 0 to 255 in a pixel, 0 to 1 in a shader. */
struct color {
	float channel[4];
};

struct picture {
	const char *name;
	int tolerance;

	enum {
		OPAQUE,
		OPAQUE_BGRA,
		OVER
	} mode;

	void (*draw)(void);
	bool (*expect)(int x, int y, struct color *pixel);
};

static const struct color solid = { { 1.0f, 51.0f / 255, 153.0f / 255, 1.0f } };
static const struct color tint = { { 204.0f / 255, 102.0f / 255, 0.0f, 204.0f / 255 } };
static unsigned vertex_words;

static uint32_t cpu_address(uint32_t offset)
{
	return GPU_MEM_BASE + offset;
}

static void put_floats(const float *values, unsigned count)
{
	CHECK((vertex_words + count) * 4 <= VERTICES_SIZE);
	for (unsigned i = 0; i < count; i++) {
		uint32_t bits;
		memcpy(&bits, &values[i], sizeof bits);
		a5xx_memory(VERTICES_AT)[vertex_words++] = bits;
	}
}

static void put_position(float x, float y)
{
	const float clip[] = { 2 * x / WIDTH - 1, 1 - 2 * y / HEIGHT, 0, 1 };
	put_floats(clip, ARRAY_SIZE(clip));
}

static void put_quad(float x, float y, float w, float h, const struct color *color)
{
	static const uint8_t corners[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 },
					       { 1, 0 }, { 1, 1 }, { 0, 1 } };
	for (unsigned i = 0; i < ARRAY_SIZE(corners); i++) {
		const float corner[] = { corners[i][0], corners[i][1] };
		put_position(x + corner[0] * w, y + corner[1] * h);
		put_floats(corner, ARRAY_SIZE(corner));
		if (color)
			put_floats(color->channel, 4);
	}
}

static void triangles(uint32_t first_word, const uint8_t *components, unsigned attributes)
{
	unsigned words = 0;
	for (unsigned i = 0; i < attributes; i++)
		words += components[i];
	a5xx_draw_triangles(cpu_address(VERTICES_AT + first_word * 4), words * 4, attributes,
			    components, (vertex_words - first_word) / words);
}

static void draw_solid(void)
{
	static const uint8_t components[] = { 4 };
	put_position(8, 8);
	put_position(40.5f, 8);
	put_position(8, 40.5f);
	a5xx_draw_program(GPU_SHADER_A_VS, GPU_SHADER_B_FS);
	a5xx_draw_consts(GPU_STAGE_FS, solid.channel, 1);
	triangles(0, components, ARRAY_SIZE(components));
}

static bool triangle_weights(int x, int y, float weights[3])
{
	weights[1] = ((float)x + 0.5f - 8) / 32.5f;
	weights[2] = ((float)y + 0.5f - 8) / 32.5f;
	weights[0] = 1 - weights[1] - weights[2];
	return weights[0] > 0 && weights[1] > 0 && weights[2] > 0;
}

static bool expect_solid(int x, int y, struct color *pixel)
{
	float weights[3];
	if (!triangle_weights(x, y, weights))
		return false;
	for (unsigned i = 0; i < 4; i++)
		pixel->channel[i] = solid.channel[i] * 255;
	return true;
}

static void draw_colored(void)
{
	static const uint8_t components[] = { 4, 4 };
	static const float corners[3][2] = { { 8, 8 }, { 40.5f, 8 }, { 8, 40.5f } };
	for (unsigned i = 0; i < 3; i++) {
		const float color[] = { i == 0, i == 1, i == 2, 1 };
		put_position(corners[i][0], corners[i][1]);
		put_floats(color, ARRAY_SIZE(color));
	}
	a5xx_draw_program(GPU_SHADER_C_VS, GPU_SHADER_C_FS);
	triangles(0, components, ARRAY_SIZE(components));
}

static bool expect_colored(int x, int y, struct color *pixel)
{
	float weights[3];
	if (!triangle_weights(x, y, weights))
		return false;
	for (unsigned i = 0; i < 3; i++)
		pixel->channel[i] = weights[i] * 255;
	pixel->channel[3] = 255;
	return true;
}

static int glyph_texel(int x, int y)
{
	return (x * 16 + y * 7) & 0xff;
}

static int image_texel(int x, int y, unsigned channel)
{
	int alpha = x / 4 * 85;
	const int color[] = { alpha * y / 15, alpha * (15 - y) / 15, alpha * (y & 1), alpha };
	return color[channel];
}

static void put_textures(void)
{
	volatile uint32_t *image = a5xx_memory(IMAGE_AT), *glyph = a5xx_memory(GLYPH_AT),
			  *white = a5xx_memory(WHITE_AT);
	for (int y = 0; y < TEXTURE_PX; y++)
		for (int x = 0; x < TEXTURE_PX; x++) {
			uint32_t texel = 0, shift = (uint32_t)x % 4 * 8;
			for (unsigned i = 0; i < 4; i++)
				texel |= (uint32_t)image_texel(x, y, i) << (i * 8);
			image[y * (TEXTURE_PITCH / 4) + x] = texel;
			volatile uint32_t *four = &glyph[y * (TEXTURE_PITCH / 4) + x / 4];
			*four = (shift ? *four : 0) | (uint32_t)glyph_texel(x, y) << shift;
			white[y * (TEXTURE_PITCH / 4) + x / 4] = ~0u;
		}
}

static void use_texture(uint32_t offset, enum gpu_tex format)
{
	a5xx_draw_texture(cpu_address(offset), TEXTURE_PX, TEXTURE_PX, TEXTURE_PITCH, format);
}

static void draw_layers(void)
{
	static const uint8_t components[] = { 4, 2 };
	static const float fade[] = { FADE, FADE, FADE, FADE };
	put_quad(QUAD_X, QUAD_Y, TEXTURE_PX, TEXTURE_PX, NULL);
	a5xx_draw_program(GPU_SHADER_D_VS, GPU_SHADER_D_FS);
	use_texture(IMAGE_AT, GPU_TEX_RGBA);
	triangles(0, components, ARRAY_SIZE(components));
	uint32_t second = vertex_words;
	put_quad(FADED_X, QUAD_Y, TEXTURE_PX, TEXTURE_PX, NULL);
	a5xx_draw_program(GPU_SHADER_D_VS, GPU_SHADER_E_FS);
	a5xx_draw_consts(GPU_STAGE_FS, fade, 1);
	triangles(second, components, ARRAY_SIZE(components));
}

static void blend_over(struct color *pixel, const struct color *source)
{
	float keep = 1 - source->channel[3] / 255;
	for (unsigned i = 0; i < 4; i++)
		pixel->channel[i] = source->channel[i] + pixel->channel[i] * keep;
}

static bool is_inside(int x, int y, int w, int h)
{
	return x >= 0 && y >= 0 && x < w && y < h;
}

static bool expect_layers(int x, int y, struct color *pixel)
{
	bool faded = x >= FADED_X;
	int across = x - (faded ? FADED_X : QUAD_X), down = y - QUAD_Y;
	struct color source;
	if (!is_inside(across, down, TEXTURE_PX, TEXTURE_PX))
		return false;
	for (unsigned i = 0; i < 4; i++)
		source.channel[i] = (float)image_texel(across, down, i) * (faded ? FADE : 1);
	blend_over(pixel, &source);
	return true;
}

static void draw_tinted(int size, enum gpu_tex format)
{
	static const uint8_t components[] = { 4, 2, 4 };
	put_quad(QUAD_X, QUAD_Y, (float)size, (float)size, &tint);
	a5xx_draw_program(GPU_SHADER_F_VS, GPU_SHADER_F_FS);
	use_texture(GLYPH_AT, format);
	triangles(0, components, ARRAY_SIZE(components));
}

static void blend_tint(struct color *pixel, float cover)
{
	struct color source;
	for (unsigned i = 0; i < 4; i++)
		source.channel[i] = tint.channel[i] * cover;
	blend_over(pixel, &source);
}

static void draw_glyph(void)
{
	draw_tinted(TEXTURE_PX, GPU_TEX_ALPHA);
}

static bool expect_glyph(int x, int y, struct color *pixel)
{
	if (!is_inside(x - QUAD_X, y - QUAD_Y, TEXTURE_PX, TEXTURE_PX))
		return false;
	blend_tint(pixel, (float)glyph_texel(x - QUAD_X, y - QUAD_Y));
	return true;
}

static void draw_scaled(void)
{
	draw_tinted(SCALED_PX, GPU_TEX_ALPHA | GPU_TEX_LINEAR);
}

static float glyph_clamped(int x, int y)
{
	x = x < 0 ? 0 : x >= TEXTURE_PX ? TEXTURE_PX - 1 : x;
	y = y < 0 ? 0 : y >= TEXTURE_PX ? TEXTURE_PX - 1 : y;
	return (float)glyph_texel(x, y);
}

/* At twice its size a pixel lies a quarter of a texel off a texel's
 * centre, to one side and then to the other. */
static bool expect_scaled(int x, int y, struct color *pixel)
{
	x -= QUAD_X;
	y -= QUAD_Y;
	if (!is_inside(x, y, SCALED_PX, SCALED_PX))
		return false;
	int near_x = x / 2, far_x = near_x + (x % 2 ? 1 : -1);
	int near_y = y / 2, far_y = near_y + (y % 2 ? 1 : -1);
	float near_row =
		glyph_clamped(near_x, near_y) * 0.75f + glyph_clamped(far_x, near_y) * 0.25f;
	float far_row = glyph_clamped(near_x, far_y) * 0.75f + glyph_clamped(far_x, far_y) * 0.25f;
	blend_tint(pixel, near_row * 0.75f + far_row * 0.25f);
	return true;
}

static void draw_rounded(void)
{
	static const uint8_t components[] = { 4, 2, 4 };
	static const float vs_consts[] = {
		WIDTH / 2.0f, -HEIGHT / 2.0f, WIDTH / 2.0f, HEIGHT / 2.0f, ROUND_X, ROUND_Y, 0, 0
	};
	static const float fs_consts[] = { 0, 0, ROUND_HALF, ROUND_HALF, ROUND_R, 0, 0, 0 };
	put_quad(ROUND_QUAD_X, ROUND_QUAD_Y, ROUND_QUAD_PX, ROUND_QUAD_PX, &tint);
	a5xx_draw_program(GPU_SHADER_G_VS, GPU_SHADER_G_FS);
	a5xx_draw_consts(GPU_STAGE_VS, vs_consts, 2);
	a5xx_draw_consts(GPU_STAGE_FS, fs_consts, 2);
	use_texture(WHITE_AT, GPU_TEX_ALPHA);
	triangles(0, components, ARRAY_SIZE(components));
}

static float beyond_half(int position, float center)
{
	float distance = (float)position + 0.5f - center;
	distance = fabsf(distance) - ROUND_HALF;
	return distance > 0 ? distance : 0;
}

static bool expect_rounded(int x, int y, struct color *pixel)
{
	float across = beyond_half(x, ROUND_X), down = beyond_half(y, ROUND_Y);
	float cover = ROUND_R + 0.5f - sqrtf(across * across + down * down);
	if (!is_inside(x - ROUND_QUAD_X, y - ROUND_QUAD_Y, ROUND_QUAD_PX, ROUND_QUAD_PX))
		return false;
	blend_tint(pixel, (cover < 0 ? 0 : cover < 1 ? cover : 1) * 255);
	return true;
}

static float gradient_level(int row, unsigned channel)
{
	static const uint8_t top[] = { 250, 10, 64, 255 }, bottom[] = { 2, 227, 64, 255 };
	return (float)(top[channel] + (bottom[channel] - top[channel]) * row / (GRADIENT_H - 1));
}

static void draw_gradient(void)
{
	static const uint8_t components[] = { 4, 2, 4 };
	for (int row = 0; row < GRADIENT_H; row++) {
		struct color color;
		for (unsigned i = 0; i < 4; i++)
			color.channel[i] = gradient_level(row, i) / 255;
		put_quad(QUAD_X, (float)(QUAD_Y + row), GRADIENT_W, 1, &color);
	}
	a5xx_draw_program(GPU_SHADER_F_VS, GPU_SHADER_F_FS);
	use_texture(WHITE_AT, GPU_TEX_ALPHA);
	triangles(0, components, ARRAY_SIZE(components));
}

static bool expect_gradient(int x, int y, struct color *pixel)
{
	if (!is_inside(x - QUAD_X, y - QUAD_Y, GRADIENT_W, GRADIENT_H))
		return false;
	for (unsigned i = 0; i < 4; i++)
		pixel->channel[i] = gradient_level(y - QUAD_Y, i);
	return true;
}

static uint32_t background(int x, int y)
{
	return 0xff000000u | (uint32_t)(x * 2) | (uint32_t)(y * 4) << 8 |
	       (uint32_t)((x ^ y) & 0x7f) << 16;
}

static void compare(const struct picture *picture)
{
	int worst = 0, wrong = 0, first_x = 0, first_y = 0;
	for (int y = 0; y < HEIGHT + GUARD_ROWS; y++)
		for (int x = 0; x < PITCH_PX; x++) {
			struct color pixel;
			uint32_t before = background(x, y);
			uint32_t after = a5xx_memory(TARGET_AT)[y * PITCH_PX + x];
			int off = 0;
			for (unsigned i = 0; i < 4; i++)
				pixel.channel[i] = (float)(before >> (i * 8) & 0xff);
			bool drawn = is_inside(x, y, WIDTH, HEIGHT) &&
				     picture->expect(x, y, &pixel);
			for (unsigned i = 0; i < 4; i++) {
				unsigned byte =
					drawn && picture->mode == OPAQUE_BGRA && i < 3 ? 2 - i : i;
				int difference = abs((int)(after >> (byte * 8) & 0xff) -
						     (int)(pixel.channel[i] + 0.5f));
				off = difference > off ? difference : off;
			}
			worst = off > worst ? off : worst;
			if (off > (drawn ? picture->tolerance : 0) && !wrong++) {
				first_x = x;
				first_y = y;
			}
		}
	CHECKF(!wrong, "%s: %d pixels off by up to %d, first %d,%d", picture->name, wrong, worst,
	       first_x, first_y);
}

static void run(const struct picture *picture)
{
	const struct gpu_target target = { cpu_address(TARGET_AT), WIDTH, HEIGHT, PITCH_PX * 4,
					   picture->mode != OPAQUE_BGRA };
	for (int y = 0; y < HEIGHT + GUARD_ROWS; y++)
		for (int x = 0; x < PITCH_PX; x++)
			a5xx_memory(TARGET_AT)[y * PITCH_PX + x] = background(x, y);
	vertex_words = 0;
	a5xx_draw_begin(&target);
	a5xx_draw_blend(picture->mode == OVER);
	picture->draw();
	a5xx_draw_submit();
	CHECKF(a5xx_draw_wait(), "%s: the GPU hangs", picture->name);
	compare(picture);
}

int a5xx_check_pictures(void)
{
	static const struct picture pictures[] = {
		{ "solid triangle", 0, OPAQUE, draw_solid, expect_solid },
		{ "solid triangle for the screen", 0, OPAQUE_BGRA, draw_solid, expect_solid },
		{ "colored triangle", 1, OPAQUE, draw_colored, expect_colored },
		{ "blended layers", 1, OVER, draw_layers, expect_layers },
		{ "tinted glyph", 1, OVER, draw_glyph, expect_glyph },
		{ "scaled glyph", 2, OVER, draw_scaled, expect_scaled },
		{ "rounded clip", 2, OVER, draw_rounded, expect_rounded },
		{ "vertical gradient", 0, OPAQUE, draw_gradient, expect_gradient },
	};
	put_textures();
	for (unsigned i = 0; i < ARRAY_SIZE(pictures); i++)
		run(&pictures[i]);
	return failures;
}
