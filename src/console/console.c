/* Line-oriented command console. An attached terminal feeds it raw bytes
 * that are edited into a line and run on return; with echo on, the
 * terminal is taken to be in raw mode, so output newlines become CRLF and
 * a prompt is shown. console_exec runs a single line for a caller with
 * its own output. A sink can say how much it takes without waiting; a
 * command with more to say than that continues on later passes of the
 * main loop, and the prompt or the caller's done comes when it ends. */
#include <string.h>
#include "asteroid.h"
#include "frame.h"
#include "display/display.h"
#include "bt/bt.h"
#include "storage/storage.h"
#include "prof.h"
#include "gpu/sgx.h"
#include "gpu/sgx_draw.h"
#include "gpu/sgx_compose.h"
#include "gpu/paint.h"
#include "sensors/hub.h"
#include "actions.h"
#include "input/touch.h"
#include "screenshot/screenshot.h"
#include "notify/notify.h"
#include "media/media.h"
#include "agenda.h"
#include "audio/speaker.h"
#include "ui/ui.h"
#include "ui/rotation.h"
#include "power.h"
#include "console.h"
#include "usb/adb.h"
#ifdef SOC_AP_LINK
#include "companion/companion.h"
#endif
#ifdef SOC_MCU_SWD
#include "sensors/mcu_swd.h"
#endif

#define LINE_LEN 128
#define PROMPT   "> "

typedef void (*out_fn)(const char *s, size_t n, void *ctx);
typedef size_t (*room_fn)(void *ctx);

static char line[LINE_LEN];
static size_t line_len;
static bool last_cr;
static out_fn term_out;
static room_fn term_room;
static void *term_ctx;
static bool term_echo;

static out_fn cur_out;
static room_fn cur_room;
static void *cur_ctx;
/* The rest of a command, run on each pass until it returns false. */
static bool (*more)(void);
static bool hurry, cur_crlf;
/* Terminal input for the running command as it is typed, and ctrl-C
 * (or ctrl-] from such input) since it started. */
static void (*pass)(const char *buf, size_t n);
static bool cancelled;

/* Lines arrive from the USB stack (CDC and adb callbacks), which also
 * runs under the display's idle hook, so a command is not run where its
 * line arrives: it waits in this slot until console_poll runs it from the
 * main loop. A terminal line uses the terminal sink of that moment, so a
 * shell that closes in between gets nothing; an exec job keeps its own
 * sink and tells its owner when it is done. */
static struct {
	bool pending, terminal;
	char line[LINE_LEN];
	out_fn out;
	room_fn room;
	void *ctx;
	void (*done)(void *ctx);
} job;

static bool running;

static void emit_to(out_fn out, void *ctx, bool crlf, const char *s, size_t n)
{
	if (!out)
		return;
	if (!crlf) {
		out(s, n, ctx);
		return;
	}
	while (n) {
		size_t k = 0;
		while (k < n && s[k] != '\n')
			k++;
		if (k)
			out(s, k, ctx);
		if (k == n)
			break;
		out("\r\n", 2, ctx);
		s += k + 1;
		n -= k + 1;
	}
}

/* Command output goes to the sink of the command being run. */
static void emit(const char *s, size_t n)
{
	emit_to(cur_out, cur_ctx, cur_crlf, s, n);
}

/* Echo and prompts go to the terminal, whatever is running: input can
 * arrive while a command runs from the main loop. */
static void term_emit(const char *s, size_t n)
{
	emit_to(term_out, term_ctx, term_echo, s, n);
}

void console_say(const char *fmt, ...)
{
	char buf[192];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof buf - 1)
		n = (int)sizeof buf - 1;
	if (n > 0)
		emit(buf, (size_t)n);
}

const char *console_skip_spaces(const char *p)
{
	while (*p == ' ' || *p == '\t')
		p++;
	return p;
}

bool console_parse_num(const char **p, int base, uint32_t *v)
{
	const char *s = console_skip_spaces(*p);
	char *end;
	if (!*s)
		return false;
	*v = (uint32_t)strtoul(s, &end, base);
	if (end == s || (*end && *end != ' ' && *end != '\t'))
		return false;
	*p = end;
	return true;
}

/* How much the sink takes now: at most a few KiB per pass, half of it
 * where newlines turn into CRLF. */
static size_t sink_room(void)
{
	size_t r = cur_room ? cur_room(cur_ctx) : SIZE_MAX;
	if (r > 4096)
		r = 4096;
	return cur_crlf ? r / 2 : r;
}

static void cmd_help(const char *args);

#ifdef SGX_BASE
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
	static const uint16_t at[][2] = { { 0, 0 },    { 1, 0 },     { 0, 1 },   { 37, 5 },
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
	for (unsigned i = 0; i < ARRAY_SIZE(at); i++)
		log_printf("sgx: format %02lx: pixel %u,%u holds %08lx\n", format, at[i][0],
			   at[i][1], buf[at[i][1] * fb.stride + at[i][0]]);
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
			sgx_compose_overlap(!strcmp(o, "on"));
		console_say("compose overlap %s\n", sgx_compose_overlap_on() ? "on" : "off");
	} else if (!strncmp(args, "mesh", 4) && (!args[4] || args[4] == ' ')) {
		const char *o = console_skip_spaces(args + 4);
		if (*o && strcmp(o, "keep") && strcmp(o, "build")) {
			console_say("usage: sgx mesh [keep | build]\n");
			return;
		}
		if (*o)
			frame_mesh_reuse(!strcmp(o, "keep"));
		console_say("mesh %s\n",
			    frame_mesh_reuse_on() ? "kept while it stays" : "built every frame");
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
				paint_overlap(!strcmp(o, "on"));
			console_say("overlap %s\n", paint_overlap_on() ? "on" : "off");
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
			    paint_overlap_on() ? ", overlap" : "",
			    paint_gpu_lost() ? ", the CPU since a failed scene" : "");
	} else if (!strcmp(args, "off")) {
		sgx_compose(false);
		console_say("off\n");
	} else if (!strcmp(args, "ui on") || !strcmp(args, "ui off")) {
		bool on = args[4] == 'n';
		console_say("%s\n", sgx_compose(on) == on ?
					    (on ? "frames on the GPU" : "frames on the CPU") :
					    "failed, see the log");
	} else if (!strcmp(args, "ui")) {
		console_say("frames on the %s\n", sgx_compose_on() ? "GPU" : "CPU");
	} else if (!strcmp(args, "inval on") || !strcmp(args, "inval off")) {
		sgx_draw_inval_data(args[7] == 'n');
		console_say("data caches %sinvalidated every frame\n",
			    args[7] == 'n' ? "" : "not ");
	} else if (!strcmp(args, "inval")) {
		console_say("data caches %sinvalidated every frame\n",
			    sgx_draw_inval_data_on() ? "" : "not ");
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
#endif

#ifdef SOC_BURST
static void cmd_burst(const char *args)
{
	burst_command(args, console_say);
}

static void cmd_cache(const char *args)
{
	cache_command(args, console_say);
}
#endif

#ifdef SOC_FAULT_KEPT
static void cmd_fault(const char *args)
{
	fault_command(console_skip_spaces(args), console_say);
}
#endif

#ifdef SOC_PMU_OTG
static void cmd_usb(const char *args)
{
	bcmpmu_otg_command(args, console_say);
}
#endif

#ifdef SOC_MODEM
static void cmd_modem(const char *args)
{
	modem_command(args, console_say);
}
#endif

#ifdef SOC_MCU_SWD
static void cmd_mcu(const char *args)
{
	mcu_command(args, console_say);
}
#endif

#ifdef SOC_AP_LINK
static void cmd_link(const char *args)
{
	if (!*args)
		companion_status(console_say);
	else if (!companion_set_mode(args))
		console_say("usage: link [normal | wristband]\n");
}
#endif

#ifdef SOC_SIM
static void cmd_sim(const char *args)
{
	sim_command(args, console_say);
}
#endif

static void cmd_echo(const char *args)
{
	console_say("%s\n", args);
}

#ifdef SGX_BASE
static const struct console_command sgx_commands[] = {
	{ "sgx",
	  "[off | state | tri [rrggbb] | tex [format] | copy [format] | paint [gpu | soft | null | overlap [on | off] | "
	  "atlas [WxH]] | compose overlap [on | off] | mesh [keep | build] | bins <1 | 2 | 4> "
	  "[from px] | ui [on | off] | inval [on | off]]",
	  cmd_sgx },
	{ 0 },
};
#endif

#ifdef SOC_PMU_OTG
static const struct console_command usb_commands[] = {
	{ "usb", "otg [auto|on]", cmd_usb },
	{ 0 },
};
#endif

#ifdef SOC_MODEM
static const struct console_command modem_commands[] = {
	{ "modem", "[park | cp norf | cplog on|off | crash [addr] | status]", cmd_modem },
	{ 0 },
};
#endif

#ifdef SOC_AP_LINK
static const struct console_command link_commands[] = {
	{ "link", "[normal | wristband]", cmd_link },
	{ 0 },
};
#endif

#ifdef SOC_MCU_SWD
static const struct console_command mcu_commands[] = {
	{ "mcu", MCU_USAGE, cmd_mcu },
	{ 0 },
};
#endif

#ifdef SOC_BURST
static const struct console_command burst_commands[] = {
	{ "burst", "[on|off]", cmd_burst },
	{ "cache", "[wait 1-3]", cmd_cache },
	{ 0 },
};
#endif

#ifdef SOC_FAULT_KEPT
static const struct console_command fault_commands[] = {
	{ "fault", "[test | hang]", cmd_fault },
	{ 0 },
};
#endif

#ifdef SOC_SIM
static const struct console_command sim_commands[] = {
	{ "sim", SIM_USAGE, cmd_sim },
	{ 0 },
};
#endif

const struct console_command *const soc_commands[] = {
#ifdef SGX_BASE
	sgx_commands,
#endif
#ifdef SOC_PMU_OTG
	usb_commands,
#endif
#ifdef SOC_MODEM
	modem_commands,
#endif
#ifdef SOC_AP_LINK
	link_commands,
#endif
#ifdef SOC_MCU_SWD
	mcu_commands,
#endif
#ifdef SOC_BURST
	burst_commands,
#endif
#ifdef SOC_FAULT_KEPT
	fault_commands,
#endif
#ifdef SOC_SIM
	sim_commands,
#endif
	NULL,
};

extern const struct console_command system_commands[], display_commands[], power_commands[],
	hw_commands[], bt_commands[], storage_commands[], hub_commands[], app_commands[];

static const struct console_command first_commands[] = {
	{ "help", "", cmd_help },
	{ 0 },
};

static const struct console_command last_commands[] = {
	{ "echo", "<text>", cmd_echo },
	{ 0 },
};

/* In the order help lists them: the SoC's own commands after the common ones. */
static const struct console_command *const common_groups[] = {
	first_commands, system_commands,  display_commands, power_commands, hw_commands,
	bt_commands,    storage_commands, hub_commands,     app_commands,   NULL,
};
static const struct console_command *const last_groups[] = { last_commands, NULL };

static const struct console_command *
find(bool (*match)(const struct console_command *c, const char *arg), const char *arg)
{
	const struct console_command *const *const lists[] = { common_groups, soc_commands,
							       last_groups };
	for (unsigned l = 0; l < ARRAY_SIZE(lists); l++)
		for (const struct console_command *const *g = lists[l]; *g; g++)
			for (const struct console_command *c = *g; c->name; c++)
				if (match(c, arg))
					return c;
	return NULL;
}

static bool list(const struct console_command *c, const char *arg)
{
	console_say("%s %s\n", c->name, c->usage);
	return false;
}

static bool named(const struct console_command *c, const char *name)
{
	return !strcmp(name, c->name);
}

static void cmd_help(const char *args)
{
	find(list, NULL);
}

static void run(const char *text)
{
	frame_busy(time_ms());
	char buf[LINE_LEN];
	size_t n = 0;
	text = console_skip_spaces(text);
	while (n < sizeof buf - 1 && text[n])
		n++;
	memcpy(buf, text, n);
	while (n && (buf[n - 1] == ' ' || buf[n - 1] == '\t' || buf[n - 1] == '\r' ||
		     buf[n - 1] == '\n'))
		n--;
	buf[n] = 0;
	if (!n)
		return;
	char *args = buf;
	while (*args && *args != ' ' && *args != '\t')
		args++;
	if (*args)
		*args++ = 0;
	args = (char *)console_skip_spaces(args);
	const struct console_command *c = find(named, buf);
	if (!c) {
		console_say("unknown command: %s\n", buf);
		return;
	}
	/* Some commands take seconds on the sleep clock. */
	bool slow = cpu_clock_is_slow();
	if (slow)
		cpu_clock_slow(false);
	c->fn(args);
	if (slow)
		cpu_clock_slow(true);
}

void console_continue(bool (*fn)(void))
{
	more = fn;
}

void console_hurry(void)
{
	hurry = true;
}

bool console_hurried(void)
{
	return running && more && hurry;
}

void console_passthrough(void (*fn)(const char *buf, size_t n))
{
	pass = fn;
}

bool console_cancelled(void)
{
	return cancelled;
}

bool console_connected(void)
{
	return cur_out != NULL;
}

size_t console_room(void)
{
	return cur_out ? sink_room() : 0;
}

void console_write(const char *s, size_t n)
{
	emit(s, n);
}

static void use_terminal(void)
{
	cur_out = term_out;
	cur_room = term_room;
	cur_ctx = term_ctx;
	cur_crlf = term_echo;
}

static void prompt(void)
{
	if (term_echo)
		term_emit(PROMPT, sizeof PROMPT - 1);
}

void console_init(void)
{
	line_len = 0;
	last_cr = false;
	term_out = NULL;
	cur_out = NULL;
	job.pending = running = false;
	more = NULL;
	pass = NULL;
}

static bool busy(void)
{
	return job.pending || running;
}

/* A command is queued or running. */
bool console_busy(void)
{
	return busy();
}

static void queue(const char *text)
{
	size_t n = strlen(text);
	if (n > LINE_LEN - 1)
		n = LINE_LEN - 1;
	memcpy(job.line, text, n);
	job.line[n] = 0;
	job.pending = true;
}

void console_input(const char *buf, size_t n)
{
	if (pass && running && job.terminal) {
		size_t k = 0;
		while (k < n && buf[k] != 0x1d)
			k++;
		if (k)
			pass(buf, k);
		if (k < n)
			cancelled = true;
		return;
	}
	for (size_t i = 0; i < n; i++) {
		char c = buf[i];
		if (c == '\r' || c == '\n') {
			bool skip = c == '\n' && last_cr;
			last_cr = c == '\r';
			if (skip)
				continue;
			if (term_echo)
				term_emit("\n", 1);
			line[line_len] = 0;
			line_len = 0;
			if (busy()) {
				term_emit("busy\n", 5);
				prompt();
			} else {
				job.terminal = true;
				queue(line);
			}
			continue;
		}
		last_cr = false;
		if (c == 0x7f || c == 0x08) {
			if (line_len) {
				while (--line_len && (line[line_len] & 0xc0) == 0x80)
					;
				if (term_echo)
					term_emit("\b \b", 3);
			}
		} else if (c == 0x03) {
			line_len = 0;
			if (term_echo)
				term_emit("^C\n", 3);
			if (running && job.terminal)
				cancelled = true;
			else
				prompt();
		} else if ((unsigned char)c >= 0x20 && c != 0x7f && line_len < LINE_LEN - 1) {
			line[line_len++] = c;
			if (term_echo)
				term_emit(&c, 1);
		}
	}
}

bool console_exec(const char *text, out_fn out, room_fn room, void *ctx, void (*done)(void *ctx))
{
	if (busy())
		return false;
	job.terminal = false;
	job.out = out;
	job.room = room;
	job.ctx = ctx;
	job.done = done;
	queue(text);
	return true;
}

void console_cancel(void *ctx)
{
	if (job.terminal || job.ctx != ctx)
		return;
	if (running) {
		cur_out = NULL;
		cur_room = NULL;
		cur_ctx = NULL;
		job.done = NULL;
	} else {
		job.pending = false;
	}
}

static void finish(void)
{
	bool term = job.terminal;
	void (*done)(void *) = job.done;
	void *ctx = job.ctx;
	more = NULL;
	pass = NULL;
	running = false;
	use_terminal();
	if (term)
		prompt();
	else if (done)
		done(ctx);
}

void console_poll(void)
{
	hurry = false;
	if (running) {
		if (more && more())
			return;
		finish();
		return;
	}
	if (!job.pending)
		return;
	job.pending = false;
	running = true;
	cancelled = false;
	if (job.terminal) {
		use_terminal();
	} else {
		cur_out = job.out;
		cur_room = job.room;
		cur_ctx = job.ctx;
		cur_crlf = false;
	}
	run(job.line);
	if (more && more())
		return;
	finish();
}

void console_attach(out_fn out, room_fn room, void *ctx, bool echo)
{
	term_out = out;
	term_room = room;
	term_ctx = ctx;
	term_echo = echo;
	line_len = 0;
	last_cr = false;
	if (job.terminal)
		job.pending = false;
	if (!running)
		use_terminal();
	prompt();
}

void console_detach(void)
{
	term_out = NULL;
	term_room = NULL;
	term_ctx = NULL;
	term_echo = false;
	line_len = 0;
	if (job.terminal)
		job.pending = false;
	if (!running || job.terminal)
		use_terminal();
}
