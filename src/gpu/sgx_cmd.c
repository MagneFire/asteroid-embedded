#include <string.h>
#include "asteroid.h"
#include "frame.h"
#include "display/display.h"
#include "gpu/sgx.h"
#include "gpu/sgx_draw.h"
#include "gpu/sgx_compose.h"
#include "gpu/paint.h"
#include "ui/ui.h"
#include "console/console.h"

/* A red triangle on a ground of the given colour (blue-grey if none),
 * drawn by the GPU into the back buffer, apex up: its y is flipped for
 * GL's origin in the bottom row, as every vertex of a frame is. Red and
 * blue swapped, or the picture upside down, show at a glance. Both
 * buffers are read back into the log, so two runs in other colours show
 * whether each buffer holds its own frame. */
static void sgx_tri(const char *arg)
{
	/* clang-format off */
	static const float verts[] = {
		-0.8f, -0.8f, 1.0f, 0.0f, 0.0f, 1.0f,
		0.8f, -0.8f, 1.0f, 0.0f, 0.0f, 1.0f,
		0.0f, 0.8f, 1.0f, 0.0f, 0.0f, 1.0f,
	};
	/* clang-format on */
	const uint32_t bytes = SGX_DRAW_SIZE * SGX_DRAW_SIZE * 4;
	uint32_t clear = 0xff4080bf;
	if (*arg) {
		char *end;
		clear = 0xff000000 | (uint32_t)strtoul(arg, &end, 16);
		if (*end) {
			console_say("usage: sgx tri [rrggbb]\n");
			return;
		}
	}
	struct sgx_times t;
	uint32_t *buf = display_backbuffer(), fb_gpu, vgpu;
	float *v;
	bool was = sgx_running();
	if (!sgx_start()) {
		console_say("failed, see the log\n");
		return;
	}
	if (!sgx_draw_setup() || !(fb_gpu = sgx_draw_map(FB_BASE, FB_SIZE)) ||
	    !(v = sgx_draw_vertices(sizeof verts, &vgpu))) {
		if (!was)
			sgx_stop();
		console_say("failed, see the log\n");
		return;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(verts); i++)
		v[i] = i % 6 == 1 ? -verts[i] : verts[i];
	const struct sgx_draw d = { .verts = vgpu, .count = 3, .kind = SGX_DRAW_FLAT };
	const struct sgx_frame f = { clear, &d, 1 };
	uint32_t gpu = fb_gpu + ((uint32_t)(uintptr_t)buf - FB_BASE);
	dcache_clean_invalidate_range(buf, bytes);
	sgx_draw_target(gpu);
	bool ok = sgx_draw_frame(&f, &t);
	if (!ok) {
		log_printf("sgx: %s\n", sgx_draw_failure());
		if (sgx_draw_refused()) {
			if (!was)
				sgx_stop();
		} else {
			sgx_log_state();
			sgx_halt();
		}
	}
	dcache_invalidate_range(buf, bytes);
	if (!ok) {
		console_say("no frame, see the log\n");
		return;
	}
	display_flip();
	frame_hold(10000);
	log_printf("sgx: frame into %08lx: geometry %lu us, render %lu us\n", gpu, t.ta_us,
		   t.render_us);
	for (unsigned i = 0; i < 2; i++) {
		const uint32_t *b = fb.buf[i];
		dcache_clean_invalidate_range(b, bytes);
		log_printf("sgx: buffer %u%s: ground %08lx, triangle %08lx\n", i,
			   b == buf ? " (this frame)" : "", b[160 * fb.stride + 4],
			   b[200 * fb.stride + 160]);
	}
	console_say("geometry %lu us, render %lu us\n", t.ta_us, t.render_us);
}

/* A 320x320 texture of rows drawn over the whole back buffer, texel for
 * pixel, each texel holding its place: bytes x, y, the high bits of
 * both, 255. A few pixels read back show in the log whether texels land
 * where they belong and in which byte order, for the format byte given
 * in hex (0d if none). */
static void sgx_tex(const char *arg)
{
	static uint32_t tex_gpu, tex_gen;
	static uint8_t *tex;
	static const uint16_t texels[][2] = { { 0, 0 },    { 1, 0 },     { 0, 1 },   { 37, 5 },
					      { 300, 17 }, { 160, 160 }, { 7, 290 }, { 319, 319 } };
	const uint32_t bytes = SGX_DRAW_SIZE * SGX_DRAW_SIZE * 4;
	char *end;
	unsigned long format = *arg ? strtoul(arg, &end, 16) : 0x0d;
	if (*arg && (*end || format > 0xff)) {
		console_say("usage: sgx tex [format byte]\n");
		return;
	}
	struct sgx_times t;
	uint32_t *buf = display_backbuffer(), fb_gpu, vgpu;
	float *v;
	bool was = sgx_running();
	if (!sgx_start()) {
		console_say("failed, see the log\n");
		return;
	}
	bool set = sgx_draw_setup();
	if (tex_gen != sgx_generation())
		tex_gpu = 0;
	if (set && !tex_gpu) {
		void *cpu;
		if ((tex_gpu = sgx_draw_alloc(bytes, &cpu))) {
			tex = cpu;
			tex_gen = sgx_generation();
		}
	}
	if (!set || !tex_gpu || !(fb_gpu = sgx_draw_map(FB_BASE, FB_SIZE)) ||
	    !(v = sgx_draw_vertices(3 * 24 + 6 * 16, &vgpu))) {
		if (!was)
			sgx_stop();
		console_say("failed, see the log\n");
		return;
	}
	for (uint32_t y = 0; y < SGX_DRAW_SIZE; y++)
		for (uint32_t x = 0; x < SGX_DRAW_SIZE; x++) {
			uint8_t *p = &tex[(y * SGX_DRAW_SIZE + x) * 4];
			p[0] = (uint8_t)x;
			p[1] = (uint8_t)y;
			p[2] = (uint8_t)(x >> 8 | (y >> 8) << 4);
			p[3] = 255;
		}
	/* A flat triangle of no area first, as a frame starts with one. */
	memset(v, 0, 3 * 24);
	static const float quad[6][2] = {
		{ 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 }
	};
	float *q = v + 18;
	for (unsigned i = 0; i < 6; i++, q += 4) {
		q[0] = quad[i][0] * 2.0f - 1.0f;
		q[1] = quad[i][1] * 2.0f - 1.0f;
		q[2] = quad[i][0];
		q[3] = quad[i][1];
	}
	const struct sgx_draw d[2] = {
		{ .verts = vgpu, .count = 3, .kind = SGX_DRAW_FLAT },
		{ .verts = vgpu + 72,
		  .count = 6,
		  .kind = SGX_DRAW_TEXTURED,
		  .blend = true,
		  .tex = tex_gpu,
		  .width = SGX_DRAW_SIZE,
		  .height = SGX_DRAW_SIZE,
		  .alpha = 255 },
	};
	const struct sgx_frame f = { 0xff000000, d, 2 };
	uint32_t gpu = fb_gpu + ((uint32_t)(uintptr_t)buf - FB_BASE);
	dcache_clean_invalidate_range(buf, bytes);
	sgx_draw_rows_format((uint8_t)format);
	sgx_draw_target(gpu);
	bool ok = sgx_draw_frame(&f, &t);
	sgx_draw_rows_format(0x0d);
	if (!ok) {
		log_printf("sgx: %s\n", sgx_draw_failure());
		if (sgx_draw_refused()) {
			if (!was)
				sgx_stop();
		} else {
			sgx_log_state();
			sgx_halt();
		}
	}
	dcache_invalidate_range(buf, bytes);
	if (!ok) {
		console_say("no frame, see the log\n");
		return;
	}
	display_flip();
	frame_hold(10000);
	for (unsigned i = 0; i < ARRAY_SIZE(texels); i++)
		log_printf("sgx: format %02lx: pixel %u,%u holds %08lx\n", format, texels[i][0],
			   texels[i][1], buf[texels[i][1] * fb.stride + texels[i][0]]);
	console_say("geometry %lu us, render %lu us\n", t.ta_us, t.render_us);
}

/* A layer drawn onto itself, kept outside a square and painted over
 * inside it, as a scene that redraws only a damaged part of a layer
 * would: a 320x320 buffer of the GPU's whose every pixel differs (R x,
 * G y, B x ^ y with the high bits of both in its two lowest bits) is
 * the frame's target and its one texture, texel for pixel, outside the
 * square (96,96)-(224,224); a flat red quad fills the square. The
 * format byte of the texture is given in hex (0d if none): the pixels
 * outside come back the same, with red and blue swapped, or wrong. */
static uint32_t copy_pixel(uint32_t x, uint32_t y)
{
	return 0xff000000 | (x & 0xff) << 16 | (y & 0xff) << 8 | ((x ^ y) & 0xfc) | x >> 8 |
	       (y >> 8) << 1;
}

static void sgx_copy(const char *arg)
{
	static uint32_t buf_gpu, buf_gen;
	static uint32_t *buf;

	enum {
		N = SGX_DRAW_SIZE,
		LO = 96,
		HI = 224,
		SHOWN = 4
	};

	const uint32_t bytes = N * N * 4, flat = 0xffff0000;
	/* The four bands round the square: x0, y0, x1, y1. */
	static const uint16_t bands[4][4] = {
		{ 0, 0, N, LO }, { 0, HI, N, N }, { 0, LO, LO, HI }, { HI, LO, N, HI }
	};
	static const float quad[6][2] = {
		{ 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 }
	};
	char *end;
	unsigned long format = *arg ? strtoul(arg, &end, 16) : 0x0d;
	if (*arg && (*end || format > 0xff)) {
		console_say("usage: sgx copy [format byte]\n");
		return;
	}
	struct sgx_times t;
	uint32_t vgpu;
	float *v;
	bool was = sgx_running();
	if (!sgx_start()) {
		console_say("failed, see the log\n");
		return;
	}
	bool set = sgx_draw_setup();
	if (buf_gen != sgx_generation())
		buf_gpu = 0;
	if (set && !buf_gpu) {
		void *cpu;
		if ((buf_gpu = sgx_draw_alloc(bytes, &cpu))) {
			buf = cpu;
			buf_gen = sgx_generation();
		}
	}
	if (!set || !buf_gpu || !(v = sgx_draw_vertices(3 * 24 + 24 * 16 + 6 * 24, &vgpu))) {
		if (!was)
			sgx_stop();
		console_say("failed, see the log\n");
		return;
	}
	for (uint32_t y = 0; y < N; y++)
		for (uint32_t x = 0; x < N; x++)
			buf[y * N + x] = copy_pixel(x, y);
	/* Positions and texels in the buffer's own rows: the first row is
	 * clip-space y = -1 and texture v = 0 alike. */
	memset(v, 0, 3 * 24);
	float *q = v + 18;
	for (unsigned b = 0; b < 4; b++)
		for (unsigned i = 0; i < 6; i++, q += 4) {
			float x = quad[i][0] ? bands[b][2] : bands[b][0],
			      y = quad[i][1] ? bands[b][3] : bands[b][1];
			q[0] = x / (N / 2) - 1.0f;
			q[1] = y / (N / 2) - 1.0f;
			q[2] = x / N;
			q[3] = y / N;
		}
	for (unsigned i = 0; i < 6; i++, q += 6) {
		q[0] = (quad[i][0] ? HI : LO) / (float)(N / 2) - 1.0f;
		q[1] = (quad[i][1] ? HI : LO) / (float)(N / 2) - 1.0f;
		q[2] = 1.0f;
		q[3] = 0.0f;
		q[4] = 0.0f;
		q[5] = 1.0f;
	}
	const struct sgx_draw d[3] = {
		{ .verts = vgpu, .count = 3, .kind = SGX_DRAW_FLAT },
		{ .verts = vgpu + 72,
		  .count = 24,
		  .kind = SGX_DRAW_TEXTURED,
		  .blend = true,
		  .tex = buf_gpu,
		  .width = N,
		  .height = N,
		  .alpha = 255 },
		{ .verts = vgpu + 72 + 24 * 16, .count = 6, .kind = SGX_DRAW_FLAT },
	};
	const struct sgx_frame f = { 0, d, 3 };
	dcache_clean_range(buf, bytes);
	sgx_draw_rows_format((uint8_t)format);
	sgx_draw_target(buf_gpu);
	bool ok = sgx_draw_frame(&f, &t);
	sgx_draw_rows_format(0x0d);
	if (!ok) {
		log_printf("sgx: %s\n", sgx_draw_failure());
		if (sgx_draw_refused()) {
			if (!was)
				sgx_stop();
		} else {
			sgx_log_state();
			sgx_halt();
		}
		console_say("no frame, see the log\n");
		return;
	}
	dcache_invalidate_range(buf, bytes);
	uint32_t same = 0, swapped = 0, wrong = 0, filled = 0, swapped_in = 0, wrong_in = 0;
	unsigned shown[2] = { 0 };
	console_say("format %02lx: geometry %lu us, render %lu us\n", format, t.ta_us, t.render_us);
	for (uint32_t y = 0; y < N; y++)
		for (uint32_t x = 0; x < N; x++) {
			bool in = x >= LO && x < HI && y >= LO && y < HI;
			uint32_t want = in ? flat : copy_pixel(x, y), got = buf[y * N + x];
			uint32_t rb = (want & 0xff00ff00) | (want & 0xff) << 16 |
				      (want >> 16 & 0xff);
			if (got == want) {
				same += !in;
				filled += in;
				continue;
			}
			if (got == rb) {
				swapped += !in;
				swapped_in += in;
				continue;
			}
			wrong += !in;
			wrong_in += in;
			if (shown[in]++ < SHOWN)
				console_say("  %lu,%lu %s: want %08lx got %08lx\n", x, y,
					    in ? "inside" : "outside", want, got);
		}
	console_say(
		"outside: %lu same, %lu red and blue swapped, %lu wrong; inside: %lu red, %lu blue, %lu wrong\n",
		same, swapped, wrong, filled, swapped_in, wrong_in);
}

static void cmd_sgx(const char *args)
{
	struct sgx_info info;
	args = console_skip_spaces(args);
	if (!strncmp(args, "tri", 3) && (!args[3] || args[3] == ' ')) {
		sgx_tri(console_skip_spaces(args + 3));
	} else if (!strncmp(args, "tex", 3) && (!args[3] || args[3] == ' ')) {
		sgx_tex(console_skip_spaces(args + 3));
	} else if (!strncmp(args, "copy", 4) && (!args[4] || args[4] == ' ')) {
		sgx_copy(console_skip_spaces(args + 4));
	} else if (!strncmp(args, "compose overlap", 15) && (!args[15] || args[15] == ' ')) {
		const char *o = console_skip_spaces(args + 15);
		if (*o && strcmp(o, "on") && strcmp(o, "off")) {
			console_say("usage: sgx compose overlap [on | off]\n");
			return;
		}
		if (*o)
			sgx_compose_overlap_set_enabled(!strcmp(o, "on"));
		console_say("compose overlap %s\n",
			    sgx_compose_overlap_is_enabled() ? "on" : "off");
	} else if (!strncmp(args, "mesh", 4) && (!args[4] || args[4] == ' ')) {
		const char *o = console_skip_spaces(args + 4);
		if (*o && strcmp(o, "keep") && strcmp(o, "build")) {
			console_say("usage: sgx mesh [keep | build]\n");
			return;
		}
		if (*o)
			frame_mesh_reuse_set_enabled(!strcmp(o, "keep"));
		console_say("mesh %s\n", frame_mesh_reuse_is_enabled() ? "kept while it stays" :
									 "built every frame");
	} else if (!strncmp(args, "bins", 4) && (!args[4] || args[4] == ' ')) {
		char *end;
		unsigned long bins = strtoul(console_skip_spaces(args + 4), &end, 10),
			      min = *end ? strtoul(end, &end, 10) : 0;
		if ((bins != 1 && bins != 2 && bins != 4) || *console_skip_spaces(end)) {
			console_say("usage: sgx bins <1 | 2 | 4> [from px]\n");
			return;
		}
		ui_glyph_bins(bins, min);
		console_say("glyphs at %lu positions per pixel from %lu px\n", bins, min);
	} else if (!strncmp(args, "paint atlas", 11) && (!args[11] || args[11] == ' ')) {
		uint32_t w, h, mw, mh;
		const char *o = console_skip_spaces(args + 11);
		if (*o) {
			char *end;
			unsigned long aw = strtoul(o, &end, 10),
				      ah = *end == 'x' ? strtoul(end + 1, &end, 10) : 0;
			if (*end || !paint_atlas(aw, ah)) {
				console_say(
					"usage: sgx paint atlas [<width>x<height>]: a width of a multiple of 32 below 512, "
					"neither a power of two\n");
				return;
			}
		}
		paint_atlas_size(&w, &h, &mw, &mh);
		console_say("atlas %lux%lu, in use %lux%lu\n", w, h, mw, mh);
	} else if (!strncmp(args, "paint", 5) && (!args[5] || args[5] == ' ')) {
		static const char *const modes[] = { [PAINT_MODE_SOFT] = "soft",
						     [PAINT_MODE_GPU] = "gpu",
						     [PAINT_MODE_NULL] = "null" };
		const char *m = console_skip_spaces(args + 5);
		unsigned i = 0;
		if (!strncmp(m, "overlap", 7) && (!m[7] || m[7] == ' ')) {
			const char *o = console_skip_spaces(m + 7);
			if (*o && strcmp(o, "on") && strcmp(o, "off")) {
				console_say("usage: sgx paint overlap [on | off]\n");
				return;
			}
			if (*o)
				paint_overlap_set_enabled(!strcmp(o, "on"));
			console_say("overlap %s\n", paint_overlap_is_enabled() ? "on" : "off");
			return;
		}
		while (*m && i < ARRAY_SIZE(modes) && strcmp(m, modes[i]))
			i++;
		if (i == ARRAY_SIZE(modes)) {
			console_say("usage: sgx paint [gpu | soft | null | overlap [on | off]]\n");
			return;
		}
		if (*m)
			paint_mode((int)i);
		console_say("paint %s%s%s\n", modes[paint_mode_now()],
			    paint_overlap_is_enabled() ? ", overlap" : "",
			    paint_gpu_lost() ? ", the CPU since a failed scene" : "");
	} else if (!strcmp(args, "off")) {
		sgx_compose_set_enabled(false);
		console_say("off\n");
	} else if (!strcmp(args, "ui on") || !strcmp(args, "ui off")) {
		bool on = args[4] == 'n';
		console_say("%s\n", sgx_compose_set_enabled(on) == on ?
					    (on ? "frames on the GPU" : "frames on the CPU") :
					    "failed, see the log");
	} else if (!strcmp(args, "ui")) {
		console_say("frames on the %s\n", sgx_compose_is_enabled() ? "GPU" : "CPU");
	} else if (!strcmp(args, "inval on") || !strcmp(args, "inval off")) {
		sgx_draw_inval_data_set_enabled(args[7] == 'n');
		console_say("data caches %sinvalidated every frame\n",
			    args[7] == 'n' ? "" : "not ");
	} else if (!strcmp(args, "inval")) {
		console_say("data caches %sinvalidated every frame\n",
			    sgx_draw_inval_data_is_enabled() ? "" : "not ");
	} else if (!strcmp(args, "state")) {
		sgx_log_state();
		console_say("in the log\n");
	} else if (*args)
		console_say(
			"usage: sgx [off | state | tri [rrggbb] | tex [format] | copy [format] | paint [gpu | soft | null | "
			"overlap [on | off] | atlas [WxH]] | compose overlap [on | off] | "
			"mesh [keep | build] | bins <1 | 2 | 4> [from px] | ui [on | off] | inval [on | off]]\n");
	else if (!sgx_start() || !sgx_query(&info))
		console_say("failed, see the log\n");
	else
		console_say(
			"core %08lx revision %08lx, software %08lx build %lu for core %lu revision %lu, options %08lx, structs %s, "
			"up in %lu us\n",
			info.core_id, info.core_revision, info.ddk_version, info.ddk_build,
			info.software_core, info.software_revision, info.build_options,
			info.structs_match ? "match" : "differ", info.start_us);
}

const struct console_command sgx_commands[] = {
	{ "sgx",
	  "[off | state | tri [rrggbb] | tex [format] | copy [format] | paint [gpu | soft | null | overlap [on | off] | "
	  "atlas [WxH]] | compose overlap [on | off] | mesh [keep | build] | bins <1 | 2 | 4> "
	  "[from px] | ui [on | off] | inval [on | off]]",
	  cmd_sgx },
	{ 0 },
};
