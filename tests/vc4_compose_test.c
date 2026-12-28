/* The tetra's drawing calls (vc4_compose.c) over the fake V3D: frames drawn by the V3D against
 * what soft.c draws, the frames the V3D refuses or fails drawn by the CPU from the calls kept,
 * the V3D going off for good after a failure, and sleep. */
#include "soc/mmu.h"
#include "vc4_fake.h"
#include "gpu/vc4_compose.c"

static unsigned cleans, sync_cleans;
static const void *last_clean, *last_sync;
static uint32_t last_clean_size, last_sync_size;

void dcache_clean_range(const void *addr, uint32_t size)
{
	cleans++;
	last_clean = addr;
	last_clean_size = size;
}

void dcache_invalidate_range(const void *addr, uint32_t size)
{
}

void dcache_clean_invalidate_range(const void *addr, uint32_t size)
{
	sync_cleans++;
	last_sync = addr;
	last_sync_size = size;
}

static const uint8_t ncomp[2] = { 4, 4 };
static const struct gpu_rect two_parts[2] = { { 4, 4, 24, 40 }, { 40, -8, 40, 30 } };

static unsigned nopaque, ntranslucent;

static void clear_frames(void)
{
	uint32_t *a = frame_px(VC4_FRAME), *b = frame_px(SOFT_FRAME);
	for (int i = 0; i < SIZE * SIZE; i++)
		a[i] = b[i] = 0xff000000u;
}

static void restart(void)
{
	vc4_suspend();
	fake_ident = 0x02443356u;
	rotate_quarter = false;
	cpu = false;
	CHECK(gpu_init());
	CHECK(gpu_is_ready());
	clear_frames();
}

/* The scene of the tests: a mesh, a translucent one, and layers over them. The calls are made
 * to the compositor or to soft.c. */
static void make_scene(void)
{
	float *vbo = vc4_ptr(VBO);
	nopaque = mesh(vbo, false);
	ntranslucent = mesh(vbo + nopaque * 8, true);
	fill_texture();
}

static bool scene_gpu(float c, float s)
{
	struct gpu_target t = target_at(VC4_FRAME, SIZE);
	float *vbo = vc4_ptr(VBO);

	gpu_draw_cpu_sync(frame_px(VC4_FRAME), SIZE * SIZE * 4);
	gpu_draw_begin(&t);
	gpu_draw_turn(c, s);
	gpu_draw_turn_vertices(vbo, nopaque + ntranslucent, 8);
	gpu_draw_program(NULL, NULL);
	gpu_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	gpu_draw_blend(true);
	gpu_draw_triangles(vc4_pa(VBO) + nopaque * 32, 32, 2, ncomp, ntranslucent);
	gpu_draw_layer_parts(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 50, 30, 0.6f, two_parts, 2);
	gpu_draw_layer_at(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, -20, 90, 0.5f);
	gpu_draw_blend(false);
	gpu_draw_layer(vc4_pa(TEXTURE), TEX, TEX, TEX * 4);
	return gpu_draw_end();
}

static void scene_soft(float c, float s)
{
	struct gpu_target t = target_at(SOFT_FRAME, SIZE);

	soft_draw_begin(&t);
	soft_draw_turn(c, s);
	soft_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	soft_draw_blend(true);
	soft_draw_triangles(vc4_pa(VBO) + nopaque * 32, 32, 2, ncomp, ntranslucent);
	soft_draw_layer_parts(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 50, 30, 0.6f, two_parts, 2);
	soft_draw_layer_at(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, -20, 90, 0.5f);
	soft_draw_blend(false);
	soft_draw_layer(vc4_pa(TEXTURE), TEX, TEX, TEX * 4);
	soft_draw_end();
}

static void alloc_is_4k_aligned(void)
{
	uint8_t *a = gpu_alloc(100, 64), *b = gpu_alloc(4096, 1), *c = gpu_alloc(32 * 32 * 4, 0);
	CHECK(a && b && c);
	CHECK(!((uintptr_t)a & 4095) && !((uintptr_t)b & 4095) && !((uintptr_t)c & 4095));
	CHECK(b >= a + 100 && c >= b + 4096);
	/* A larger alignment is kept, counted from the pool. */
	uint32_t size;
	uint8_t *pool = soft_pool(&size), *d = gpu_alloc(16, 8192);
	CHECK(d && !((uintptr_t)(d - pool) & 8191));
	/* On the CPU too. */
	restart();
	cpu = true;
	uint8_t *e = gpu_alloc(16, 16);
	CHECK(e && !((uintptr_t)e & 4095));
	cpu = false;
}

static void lifecycle(void)
{
	vc4_suspend();
	CHECK(!gpu_is_ready());
	CHECK(gpu_init() && gpu_is_ready());
	CHECK(gpu_selftest() && gpu_is_ready());
	CHECK(strstr(lastlog, "draw self-test ok"));
	CHECK(!cpu);
}

/* A frame the V3D draws, as soft.c draws it. */
static void frame_on_gpu(void)
{
	restart();
	make_scene();
	uint32_t lists = binned_lists, renders = rendered_lists;
	unsigned c0 = cleans, s0 = sync_cleans;

	CHECK(scene_gpu(1.0f, 0.0f));
	CHECK(gpu_draw_is_untouched());
	CHECK(binned_lists == lists + 1 && rendered_lists == renders + 1);
	/* The picture's lines were dropped before the V3D drew it, the texture's cleaned. */
	CHECK(sync_cleans == s0 + 1 && last_sync == frame_px(VC4_FRAME) &&
	      last_sync_size == SIZE * SIZE * 4);
	CHECK(cleans == c0 + 3);
	CHECK(last_clean == vc4_ptr(TEXTURE) && last_clean_size == TEX * TEX * 4);
	gpu_draw_cpu_sync(frame_px(VC4_FRAME), SIZE * SIZE * 4);
	CHECK(sync_cleans == s0 + 2);

	scene_soft(1.0f, 0.0f);
	CHECK(differing(3) * 50 < SIZE * SIZE);

	/* A new frame is not untouched until it is drawn. */
	struct gpu_target t = target_at(VC4_FRAME, SIZE);
	gpu_draw_begin(&t);
	CHECK(!gpu_draw_is_untouched());
	CHECK(gpu_draw_end());
	CHECK(gpu_draw_is_untouched());
}

/* Only the vertices the frame says are turned are, and the caller's stay as they are. */
static void turned_vertices(void)
{
	restart();
	float *vbo = vc4_ptr(VBO);
	/* clang-format off */
	static const float tris[48] = {
		/* red, bottom left, stays */
		-1, -1,    0, 1, 1, 0, 0, 1,
		-0.5f, -1, 0, 1, 1, 0, 0, 1,
		-1, -0.5f, 0, 1, 1, 0, 0, 1,
		/* green, top left, turned a quarter clockwise to the top right */
		-1, 1,     0, 1, 0, 1, 0, 1,
		-0.5f, 1,  0, 1, 0, 1, 0, 1,
		-1, 0.5f,  0, 1, 0, 1, 0, 1,
	};
	/* clang-format on */
	float keep[48];
	memcpy(vbo, tris, sizeof tris);
	memcpy(keep, tris, sizeof tris);
	struct gpu_target t = target_at(VC4_FRAME, SIZE);

	gpu_draw_begin(&t);
	gpu_draw_turn(0.0f, 1.0f);
	gpu_draw_turn_vertices(vbo + 3 * 8, 3, 8);
	gpu_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, 6);
	CHECK(gpu_draw_end());
	CHECK(gpu_draw_is_untouched());
	const uint32_t *px = frame_px(VC4_FRAME);
	CHECK((px[124 * SIZE + 4] & 0xffffff) == 0xff0000);
	CHECK((px[4 * SIZE + 124] & 0xffffff) == 0x00ff00);
	CHECK((px[4 * SIZE + 4] & 0xffffff) == 0 && (px[124 * SIZE + 124] & 0xffffff) == 0);
	CHECK(!memcmp(vbo, keep, sizeof keep));

	/* More ranges than are kept refuse the frame, which the CPU draws. */
	gpu_draw_begin(&t);
	for (unsigned i = 0; i < ARRAY_SIZE(turned) + 1; i++)
		gpu_draw_turn_vertices(vbo, 3, 8);
	gpu_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, 6);
	CHECK(gpu_draw_end());
	CHECK(!gpu_draw_is_untouched() && gpu_is_ready());
}

/* A quarter turn drawn by the V3D against soft.c turning the finished frame. */
static void quarter_turn_like_soft(void)
{
	restart();
	make_scene();
	CHECK(scene_gpu(0.0f, 1.0f));
	CHECK(gpu_draw_is_untouched());
	rotate_quarter = true;
	scene_soft(0.0f, 1.0f);
	rotate_quarter = false;
	CHECK(differing(3) * 30 < SIZE * SIZE);

	/* The layer at the origin was turned to the top right: its opaque texel (63, 3) is at
	 * pixel (124, 63), R, G, B in the frame's order. */
	const uint32_t *px = frame_px(VC4_FRAME), *tex = vc4_ptr(TEXTURE);
	uint32_t t = tex[3 * TEX + 63];
	CHECK(t >> 24 == 0xff);
	uint32_t want = (t & 0xff00) | (t & 0xff) << 16 | (t >> 16 & 0xff);
	uint32_t got = px[63 * SIZE + 124] & 0xffffff;
	for (int c = 0; c < 24; c += 8)
		CHECK(abs((int)(got >> c & 0xff) - (int)(want >> c & 0xff)) <= 2);
}

static void expect_replayed(const char *what)
{
	if (differing(0)) {
		printf("%s: not the CPU's frame\n", what);
		failures++;
	}
}

/* Frames the V3D refuses are drawn by the CPU from the calls kept, and the V3D goes on. */
static void refused_frames(void)
{
	restart();
	make_scene();
	uint32_t lists = binned_lists + rendered_lists;

	/* A layer whose rows are not its width apart. */
	struct gpu_target t = target_at(VC4_FRAME, SIZE), ts = target_at(SOFT_FRAME, SIZE);
	const struct gpu_rect whole = { 0, 0, TEX, TEX };
	gpu_draw_begin(&t);
	gpu_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	gpu_draw_layer_parts(vc4_pa(TEXTURE), TEX, TEX, TEX * 4 + 64, 10, 10, 1.0f, &whole, 1);
	CHECK(gpu_draw_end());
	CHECK(!gpu_draw_is_untouched() && gpu_is_ready() && !cpu);
	CHECK(binned_lists + rendered_lists == lists);
	CHECK(strstr(lastlog, "rows are not its width"));
	soft_draw_begin(&ts);
	soft_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	soft_draw_layer_parts(vc4_pa(TEXTURE), TEX, TEX, TEX * 4 + 64, 10, 10, 1.0f, &whole, 1);
	soft_draw_end();
	expect_replayed("pitch");

	/* A texture not on a 4 KiB boundary, which the V3D's driver refuses. */
	clear_frames();
	gpu_draw_begin(&t);
	gpu_draw_blend(true);
	gpu_draw_triangles(vc4_pa(VBO) + nopaque * 32, 32, 2, ncomp, ntranslucent);
	gpu_draw_layer_at(vc4_pa(TEXTURE) + 64, 32, 32, 128, 20, 20, 0.7f);
	CHECK(gpu_draw_end());
	CHECK(!gpu_draw_is_untouched() && gpu_is_ready() && !cpu);
	CHECK(binned_lists + rendered_lists == lists);
	CHECK(strstr(lastlog, "texture the V3D cannot take"));
	soft_draw_begin(&ts);
	soft_draw_blend(true);
	soft_draw_triangles(vc4_pa(VBO) + nopaque * 32, 32, 2, ncomp, ntranslucent);
	soft_draw_layer_at(vc4_pa(TEXTURE) + 64, 32, 32, 128, 20, 20, 0.7f);
	soft_draw_end();
	expect_replayed("alignment");

	/* A round layer, and a turn that comes before it. */
	clear_frames();
	gpu_draw_begin(&t);
	gpu_draw_turn(1.0f, 0.0f);
	gpu_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	gpu_draw_layer_round(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 30, 30, 1.0f);
	CHECK(gpu_draw_end());
	CHECK(!gpu_draw_is_untouched() && gpu_is_ready());
	CHECK(strstr(lastlog, "round layer"));
	soft_draw_begin(&ts);
	soft_draw_turn(1.0f, 0.0f);
	soft_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	soft_draw_layer_round(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 30, 30, 1.0f);
	soft_draw_end();
	expect_replayed("round");

	/* Triangles of another vertex layout. */
	clear_frames();
	gpu_draw_begin(&t);
	gpu_draw_triangles(vc4_pa(VBO), 32, 1, ncomp, nopaque);
	CHECK(gpu_draw_end());
	CHECK(strstr(lastlog, "another vertex layout") && gpu_is_ready());

	/* A target the V3D does not draw into, refused by its driver. */
	t.pitch_bytes += 64;
	clear_frames();
	gpu_draw_begin(&t);
	gpu_draw_end();
	CHECK(gpu_is_ready() && !cpu);
	t = target_at(VC4_FRAME, SIZE);

	/* After all of them the next frame is the V3D's. */
	clear_frames();
	lists = binned_lists;
	CHECK(scene_gpu(1.0f, 0.0f));
	CHECK(gpu_draw_is_untouched() && binned_lists == lists + 1);
}

/* More calls than are kept: drawn by the V3D all the same, but lost if it refuses. */
static void too_many_calls(void)
{
	restart();
	make_scene();
	struct gpu_target t = target_at(VC4_FRAME, SIZE);
	uint32_t lists = binned_lists;

	gpu_draw_begin(&t);
	for (unsigned i = 0; i < MAX_OPS + 10; i++)
		gpu_draw_blend(i & 1);
	gpu_draw_blend(false);
	gpu_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	CHECK(gpu_draw_end());
	CHECK(gpu_draw_is_untouched() && binned_lists == lists + 1);

	gpu_draw_begin(&t);
	for (unsigned i = 0; i < MAX_OPS + 10; i++)
		gpu_draw_blend(i & 1);
	gpu_draw_layer_round(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 30, 30, 1.0f);
	CHECK(!gpu_draw_end());
	CHECK(strstr(lastlog, "a frame lost"));
	CHECK(!gpu_is_ready() && !cpu);

	/* Too many rectangles for the CPU's copy of them are no reason to refuse. */
	restart();
	struct gpu_rect many[MAX_RECTS + 1];
	for (unsigned i = 0; i < ARRAY_SIZE(many); i++)
		many[i] = (struct gpu_rect){ (int)(i % 8) * 4, (int)(i % 16) * 4, 4, 4 };
	gpu_draw_begin(&t);
	gpu_draw_layer_parts(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 0, 0, 1.0f, many,
			     ARRAY_SIZE(many));
	CHECK(gpu_draw_end() && gpu_draw_is_untouched());
}

/* A frame the V3D fails leaves it off for good and is drawn by the CPU. */
static void failed_frame(void)
{
	restart();
	make_scene();
	uint32_t lists = binned_lists;
	struct gpu_target t = target_at(VC4_FRAME, SIZE), ts = target_at(SOFT_FRAME, SIZE);

	gpu_draw_begin(&t);
	gpu_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	gpu_draw_blend(true);
	gpu_draw_layer_at(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 20, 20, 0.5f);
	/* A shader the fake cannot run stands for the V3D failing. */
	uint32_t *code = at(shader_pa[FS_COLOR]);
	code[1] = 0xf0000000u;
	CHECK(gpu_draw_end());
	CHECK(cpu && !gpu_is_ready() && !gpu_draw_is_untouched());
	CHECK(binned_lists == lists + 1);
	CHECK(strstr(lastlog, "composing on the CPU"));
	soft_draw_begin(&ts);
	soft_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, nopaque);
	soft_draw_blend(true);
	soft_draw_layer_at(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 20, 20, 0.5f);
	soft_draw_end();
	expect_replayed("failed frame");

	/* Every later frame is the CPU's, and so are sleep and wake. */
	lists = binned_lists;
	unsigned s0 = sync_cleans, c0 = cleans;
	clear_frames();
	make_scene();
	CHECK(scene_gpu(1.0f, 0.0f));
	CHECK(!gpu_draw_is_untouched() && binned_lists == lists);
	scene_soft(1.0f, 0.0f);
	expect_replayed("after a failure");
	CHECK(cleans == c0 && sync_cleans == s0);
	CHECK(!gpu_is_ready());
	gpu_suspend();
	CHECK(gpu_init() && !gpu_is_ready() && gpu_selftest() && !gpu_is_ready());
	CHECK(binned_lists == lists);
}

/* A V3D that does not come up, now or after sleep, or does not pass its selftest. */
static void does_not_come_up(void)
{
	restart();
	gpu_suspend();
	fake_ident = 0;
	CHECK(gpu_init());
	CHECK(cpu && !gpu_is_ready());
	CHECK(strstr(lastlog, "composing on the CPU"));
	fake_ident = 0x02443356u;
	CHECK(gpu_init() && !gpu_is_ready());
	gpu_suspend();
	CHECK(gpu_init() && !gpu_is_ready());

	/* One that is off when its selftest is asked for. */
	restart();
	vc4_suspend();
	lastlog[0] = 0;
	CHECK(gpu_selftest());
	CHECK(cpu && !gpu_is_ready());
	CHECK(strstr(lastlog, "composing on the CPU"));
	CHECK(gpu_selftest());
}

/* The V3D is off while the watch sleeps, and starts again. */
static void sleep_and_wake(void)
{
	restart();
	make_scene();
	CHECK(scene_gpu(1.0f, 0.0f));
	CHECK(gpu_draw_is_untouched());

	gpu_suspend();
	CHECK(!gpu_is_ready() && !cpu && !gpu_draw_is_untouched());
	/* A frame while it is off is the CPU's. */
	uint32_t lists = binned_lists;
	clear_frames();
	CHECK(scene_gpu(1.0f, 0.0f));
	CHECK(!gpu_draw_is_untouched() && binned_lists == lists);
	scene_soft(1.0f, 0.0f);
	expect_replayed("while asleep");

	CHECK(gpu_init());
	CHECK(gpu_is_ready() && !cpu);
	clear_frames();
	CHECK(scene_gpu(1.0f, 0.0f));
	CHECK(gpu_draw_is_untouched() && binned_lists == lists + 1);
	scene_soft(1.0f, 0.0f);
	CHECK(differing(3) * 50 < SIZE * SIZE);
	/* Again, for a second night. */
	gpu_suspend();
	CHECK(gpu_init() && gpu_is_ready());
}

/* Painting is the CPU's in every case. */
static void painting(void)
{
	restart();
	uint32_t *layer = vc4_ptr(TEXTURE);
	const int32_t clip[4] = { 0, 0, 16, 16 };
	memset(layer, 0, 16 * 16 * 4);
	CHECK(paint_begin(layer, 16, 16, 16));
	paint_rect(0, 0, 4, 4, clip, 0xff0000ffu, true);
	paint_end();
	paint_finish();
	CHECK(layer[0] == 0xff0000ffu && layer[16 * 4] == 0);
}

int main(void)
{
	vc4_host_pool = aligned_alloc(4096, GPU_SIZE);
	memset(vc4_host_pool, 0, GPU_SIZE);
	gpu_host_base = (uintptr_t)vc4_host_pool - GPU_BASE;

	alloc_is_4k_aligned();
	lifecycle();
	frame_on_gpu();
	turned_vertices();
	quarter_turn_like_soft();
	refused_frames();
	too_many_calls();
	failed_frame();
	does_not_come_up();
	sleep_and_wake();
	painting();
	free(vc4_host_pool);
	if (failures) {
		printf("%d failures\n", failures);
		return 1;
	}
	printf("vc4_compose: ok\n");
	return 0;
}
