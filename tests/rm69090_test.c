/* The RM69090's driver against a panel that keeps its picture, with its
 * windows and pixel formats as the datasheet has them. */
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "display/display_rm69090.c"
#include "check.h"

#define WIDTH  402
#define HEIGHT 476
#define OFFSET 40

static const struct dcs_step on_table[] = { { 0x11, 0, 0, { 0 } }, { 0x80, 1, 0, { 0x4f } } };
static const struct board test_board = { .name = "beluga",
					 .panel = { .width = WIDTH,
						    .height = HEIGHT,
						    .col_offset = OFFSET,
						    .te_gpio = 11,
						    .reset_gpio = 10,
						    .spi_bus = 5,
						    .spi_cs = 3,
						    .spi_mode = 3,
						    .spi_hz = 48000000,
						    .dc_gpio = 46,
						    .refresh_hz = 60,
						    .power_on_steps = on_table,
						    .on_n = ARRAY_SIZE(on_table) } };
const struct board *board = &test_board;

static struct {
	uint8_t command, format;
	uint32_t given, x, y, columns[2], rows[2], wrong;
	uint8_t params[4], held[2];
	unsigned held_n;
	uint32_t memory[HEIGHT][WIDTH];
} panel;

static unsigned data_line = 1;

/* The scan: its tearing line is high in the blanking. */
#define SCAN_CYCLES  800000u
#define BLANK_CYCLES 40000u
static uint32_t cycles;

/* The pixel format and first row of the writes since writes was cleared. */
static struct {
	uint8_t format;
	uint32_t y;
} windows[256];

static unsigned writes;

uint32_t readl(uint32_t addr)
{
	return cycles += 40;
}

uint32_t time_us(void)
{
	return readl(DWT_CYCCNT) / 48;
}

uint32_t time_ms(void)
{
	return time_us() / 1000;
}

const struct board *board_by_panel_id(const uint8_t raw[3][2], enum rm69090_framing *by)
{
	return &test_board;
}

enum rm69090_framing board_detect_panel(const uint8_t raw[3][2])
{
	return 0;
}

bool board_detect_kept(void)
{
	return true;
}

void reboot(void)
{
	__builtin_abort();
}

void tsl258x_crop_line(uint32_t y, uint32_t x, uint32_t w, const uint16_t *rgb565)
{
}

static uint32_t from_565(uint32_t pixel)
{
	uint32_t red = pixel >> 11, green = pixel >> 5 & 63, blue = pixel & 31;
	return (red << 3 | red >> 2) << 16 | (green << 2 | green >> 4) << 8 |
	       (blue << 3 | blue >> 2);
}

static void store(uint32_t color)
{
	uint32_t x = panel.x - OFFSET;
	if (x >= WIDTH || panel.y >= HEIGHT || panel.y > panel.rows[1]) {
		panel.wrong++;
		return;
	}
	panel.memory[panel.y][x] = color;
	if (++panel.x > panel.columns[1]) {
		panel.x = panel.columns[0];
		panel.y++;
	}
}

static void pixel_byte(uint8_t byte)
{
	switch (panel.format) {
	case 0x71:
		store(byte * 0x10101u);
		break;
	case 0x75:
		panel.held[panel.held_n++] = byte;
		if (panel.held_n == 2) {
			store(from_565((uint32_t)panel.held[0] << 8 | panel.held[1]));
			panel.held_n = 0;
		}
		break;
	default:
		panel.wrong++;
	}
}

static void take_command(uint8_t cmd)
{
	panel.wrong += panel.held_n;
	panel.command = cmd;
	panel.given = panel.held_n = 0;
	if (cmd == 0x2c) {
		windows[writes % ARRAY_SIZE(windows)].format = panel.format;
		windows[writes++ % ARRAY_SIZE(windows)].y = panel.rows[0];
		panel.x = panel.columns[0];
		panel.y = panel.rows[0];
		/* Windows start and end on even pixels only. */
		panel.wrong += (panel.columns[0] & 1) || !(panel.columns[1] & 1) ||
			       (panel.rows[0] & 1) || !(panel.rows[1] & 1);
	}
}

static void take_data(const uint8_t *data, unsigned len)
{
	for (unsigned i = 0; i < len; i++) {
		if (panel.command == 0x2c) {
			pixel_byte(data[i]);
			continue;
		}
		if (panel.given < sizeof panel.params)
			panel.params[panel.given] = data[i];
		panel.given++;
		const uint8_t *params = panel.params;
		if (panel.command == 0x3a)
			panel.format = data[i];
		if (panel.given == 4 && (panel.command == 0x2a || panel.command == 0x2b)) {
			uint32_t *range = panel.command == 0x2a ? panel.columns : panel.rows;
			range[0] = (uint32_t)params[0] << 8 | params[1];
			range[1] = (uint32_t)params[2] << 8 | params[3];
		}
	}
}

void gpio_set(unsigned pin, unsigned level_set)
{
	if (pin == 46)
		data_line = level_set;
}

unsigned gpio_get(unsigned pin)
{
	if (pin != 11)
		return 0;
	return readl(DWT_CYCCNT) % SCAN_CYCLES < BLANK_CYCLES;
}

static bool pad_is_select;

void gpio_config(unsigned pin, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	if (pin == 46)
		pad_is_select = false;
}

void pad_config(unsigned pad, unsigned func, unsigned flags)
{
	pad_is_select = pad == 46 && func == 1 && (flags & ~PAD_STRONG) == PAD_NCE(2);
}

void pad_set(const struct board_mcu_pad *pad)
{
}

int iom_spi_init(unsigned bus, uint32_t rate_hz, unsigned mode)
{
	return 0;
}

void iom_spi_set_hz(unsigned bus, uint32_t rate_hz, unsigned mode)
{
}

/* What was started, read only once it is waited for, so that a buffer
 * used again too early shows. */
struct transfer {
	const uint8_t *data;
	uint8_t copied[4], cmd;
	unsigned len;
};
static struct transfer filled[QUEUE_WRITES], started[QUEUE_WRITES];
static unsigned filled_count, started_count, failing, queue_runs;
static bool by_queue;
static int finished;

/* How often a transfer is still seen as busy, 0 until it is waited for. */
static unsigned busy_polls, polls_left;
static const uint8_t *band_data[BANDS + 1];
static unsigned band_data_count;

static void note_band(const uint8_t *data)
{
	for (unsigned i = 0; i < band_data_count; i++)
		if (band_data[i] == data)
			return;
	if (band_data_count < ARRAY_SIZE(band_data))
		band_data[band_data_count++] = data;
}

static void finish(void)
{
	unsigned count = started_count;
	started_count = 0;
	if (count && by_queue && failing && !--failing) {
		finished = -5;
		return;
	}
	for (unsigned i = 0; i < count; i++) {
		const struct transfer *one = &started[i];
		panel.wrong += pad_is_select != by_queue;
		if (by_queue)
			take_command(one->cmd);
		if (one->len > 4)
			note_band(one->data);
		take_data(one->len > 4 ? one->data : one->copied, one->len);
	}
}

bool iom_spi_is_busy(unsigned bus)
{
	if (started_count && polls_left && !--polls_left)
		finish();
	return started_count;
}

int iom_spi_wait(unsigned bus)
{
	finish();
	int result = finished;
	finished = 0;
	return result;
}

static struct transfer transfer(uint8_t cmd, const void *data, unsigned len)
{
	struct transfer one = { .data = data, .cmd = cmd, .len = len };
	panel.wrong += !len || len > 4095;
	memcpy(one.copied, data, len < 4 ? len : 4);
	return one;
}

int iom_queue_write(unsigned bus, unsigned select, uint8_t cmd, const void *data, unsigned len)
{
	if (filled_count == QUEUE_WRITES) {
		panel.wrong++;
		return -1;
	}
	filled[filled_count++] = transfer(cmd, data, len);
	return 0;
}

void iom_queue_drop(void)
{
	filled_count = 0;
}

int iom_queue_run(unsigned bus, unsigned dc_select)
{
	panel.wrong += dc_select != 0 || started_count;
	memcpy(started, filled, sizeof started);
	started_count = filled_count;
	filled_count = 0;
	polls_left = busy_polls;
	by_queue = true;
	queue_runs++;
	return 0;
}

void iom_stop(unsigned bus)
{
}

int iom_spi_write(unsigned bus, unsigned select, const void *data, unsigned len, bool cont)
{
	iom_spi_wait(bus);
	panel.wrong += pad_is_select;
	if (data_line)
		take_data(data, len);
	else
		take_command(*(const uint8_t *)data);
	return 0;
}

int iom_spi_write_start(unsigned bus, unsigned select, const void *data, unsigned len, bool cont)
{
	iom_spi_wait(bus);
	panel.wrong += !data_line;
	started[0] = transfer(0, data, len);
	started_count = 1;
	polls_left = busy_polls;
	by_queue = false;
	return 0;
}

int iom_spi_read(unsigned bus, unsigned select, void *data, unsigned len, bool cont)
{
	memset(data, 0, len);
	return 0;
}

static uint16_t picture[HEIGHT][WIDTH];

static void draw(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
	writes = 0;
	ui_draw_begin(x, y, w, h);
	for (uint32_t row = y; row < y + h; row++)
		ui_draw_line(row, x, w, &picture[row][x]);
	ui_draw_end();
	display_wait_idle();
}

static uint32_t differing(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
	uint32_t count = 0;
	for (uint32_t row = y; row < y + h; row++)
		for (uint32_t i = x; i < x + w; i++)
			count += panel.memory[row][i] != from_565(picture[row][i]);
	return count;
}

/* The most a part of any colour is off. */
static uint32_t worst(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
	uint32_t most = 0;
	for (uint32_t row = y; row < y + h; row++)
		for (uint32_t i = x; i < x + w; i++)
			for (unsigned shift = 0; shift < 24; shift += 8) {
				uint32_t seen = panel.memory[row][i] >> shift & 0xff,
					 drawn = from_565(picture[row][i]) >> shift & 0xff;
				uint32_t off = seen > drawn ? seen - drawn : drawn - seen;
				most = off > most ? off : most;
			}
	return most;
}

static uint32_t next_random(void)
{
	static uint32_t state = 1;
	return state = state * 1103515245u + 12345u, state >> 8;
}

/* None of it grey. */
static void noise(void)
{
	for (uint32_t row = 0; row < HEIGHT; row++)
		for (uint32_t x = 0; x < WIDTH; x++)
			do
				picture[row][x] = (uint16_t)next_random();
			while (picture[row][x] >> 11 == (picture[row][x] & 31));
}

static uint16_t neutral(uint32_t green)
{
	return (uint16_t)(green >> 1 << 11 | green << 5 | green >> 1);
}

static void fill_rows(uint32_t y, uint32_t h, uint32_t step)
{
	for (uint32_t row = y; row < y + h; row++)
		for (uint32_t x = 0; x < WIDTH; x++)
			picture[row][x] = neutral((x / 3 + row * step) & 63);
}

/* Each RGB565 colour as the last of 4 pixels. */
static void test_colors(void)
{
	_Alignas(4) uint8_t out[8];
	uint32_t greys = 0, wrong = 0;
	for (uint32_t color = 0; color < 0x10000; color++) {
		uint32_t red = color >> 11, green = color >> 5 & 63, blue = color & 31;
		int off = (int)red - (int)(green >> 1);
		bool grey = red == blue && off >= -1 && off <= 1;
		_Alignas(4) const uint16_t pixels[4] = { 0xffff, 0x0000, 0x8410, (uint16_t)color };
		wrong += pack_grey(out, pixels, 4) != grey;
		greys += grey;
		wrong += out[0] != 0xff || out[1] != 0;
		if (grey)
			wrong += out[2] != 0x82 || out[3] != (green << 2 | green >> 4);
		pack_rgb565(out, pixels, 4);
		wrong += out[0] != 0xff || out[1] != 0xff || out[4] != 0x84 || out[5] != 0x10 ||
			 out[6] != color >> 8 || out[7] != (color & 0xff);
	}
	CHECK(greys == 32 * 2 * 3 - 4 && !wrong);
	/* A grey sent as RGB565, from another buffer and in place. */
	uint8_t shades[64], swapped[128], in_place[128];
	for (uint32_t green = 0; green < 64; green++)
		shades[green] = in_place[green] = (uint8_t)(green << 2 | green >> 4);
	pack_grey_as_rgb565(swapped, shades, 64);
	pack_grey_as_rgb565(in_place, in_place, 64);
	for (uint32_t green = 0; green < 64; green++)
		wrong += (swapped[2 * green] << 8 | swapped[2 * green + 1]) != neutral(green);
	CHECK(!wrong && !memcmp(swapped, in_place, sizeof swapped));
}

/* Lines of runs and single pixels, of each short width, at both alignments
 * of the pixels and of the greys. */
static void test_runs(void)
{
	_Alignas(4) uint8_t out[140];
	_Alignas(4) uint16_t pixels[72];
	uint32_t wrong = 0;
	for (uint32_t round = 0; round < 20000; round++) {
		uint32_t count = 2 + next_random() % 32 * 2, before = next_random() % 2 * 2;
		uint16_t *line = pixels + (round & 1);
		uint32_t step = 1 + next_random() % 12;
		for (uint32_t i = 0; i < count; i++)
			line[i] = i % step ? line[i - 1] : neutral(next_random() & 63);
		memset(out, 0x55, sizeof out);
		wrong += !pack_grey(out + before, line, count);
		for (uint32_t i = 0; i < count; i++) {
			uint32_t green = line[i] >> 5 & 63;
			wrong += out[before + i] != (green << 2 | green >> 4);
		}
		wrong += out[before + count] != 0x55 || (before && out[1] != 0x55);
		line[next_random() % count] = 0x07e0;
		wrong += pack_grey(out + before, line, count) || out[before + count] != 0x55;
		memset(out, 0x55, sizeof out);
		pack_rgb565(out, line, count);
		for (uint32_t i = 0; i < count; i++)
			wrong += (out[2 * i] << 8 | out[2 * i + 1]) != line[i];
		wrong += out[2 * count] != 0x55;
	}
	CHECK(!wrong);
}

static bool sent(uint32_t grey, uint32_t rgb565)
{
	uint32_t greys = 0;
	for (unsigned i = 0; i < writes; i++)
		greys += windows[i].format == 0x71;
	return greys == grey && writes == grey + rgb565 && !panel.wrong;
}

static void test_draw(void)
{
	noise();
	draw(0, 0, WIDTH, HEIGHT);
	CHECK(!differing(0, 0, WIDTH, HEIGHT) && sent(0, HEIGHT / 4));
	noise();
	draw(20, 30, 22, 22);
	CHECK(!differing(20, 30, 22, 22) && sent(0, 6));

	fill_rows(0, HEIGHT, 1);
	draw(0, 0, WIDTH, HEIGHT);
	CHECK(worst(0, 0, WIDTH, HEIGHT) <= 8 && sent(60, 0));

	/* A colour in an odd row takes the row before with it, one in an
	 * even row or in the first two rows does not. */
	picture[23][WIDTH - 1] = 0xf800;
	picture[HEIGHT - 1][0] = 0x001f;
	draw(0, 0, WIDTH, HEIGHT);
	CHECK(windows[2].y == 16 && windows[2].format == 0x71);
	CHECK(windows[3].y == 22 && windows[3].format == 0x75 && windows[4].y == 26);
	CHECK(!differing(0, 22, WIDTH, 4) && !differing(0, 474, WIDTH, 2) && sent(59, 2) &&
	      worst(0, 0, WIDTH, HEIGHT) <= 8);
	fill_rows(0, 16, 1);
	picture[4][20] = 0xf800;
	draw(0, 0, WIDTH, 8);
	CHECK(sent(1, 1) && windows[1].y == 4 && !differing(0, 4, WIDTH, 4));
	picture[1][20] = 0xf800;
	draw(0, 0, WIDTH, 8);
	CHECK(windows[0].y == 0 && windows[0].format == 0x75 && sent(0, 2) &&
	      !differing(0, 0, WIDTH, 8));

	/* Boxes that do not fill their last band. */
	fill_rows(100, 20, 3);
	draw(18, 100, 202, 20);
	CHECK(worst(18, 100, 202, 20) <= 8 && sent(3, 0));
	noise();
	draw(18, 130, 202, 22);
	CHECK(!differing(18, 130, 202, 22) && sent(0, 6));

	/* The panel does not take an odd start or width. */
	draw(19, 130, 202, 22);
	CHECK(!writes);
	draw(18, 130, 201, 22);
	CHECK(!writes && !panel.wrong);

	CHECK(!timeouts && !errors);

	/* A panel started again is on RGB565. */
	fill_rows(200, 40, 1);
	draw(0, 200, WIDTH, 40);
	CHECK(panel.format == 0x71);
	display_sleep();
	display_wake();
	CHECK(panel.format == 0x75);
	draw(0, 200, WIDTH, 40);
	CHECK(panel.format == 0x71 && worst(0, 200, WIDTH, 40) <= 8 && !panel.wrong);
	/* So is one that was with the AP, which has its own. */
	display_lend();
	CHECK(panel.format == 0x77);
	display_reclaim();
	display_wake();
	draw(0, 200, WIDTH, 40);
	CHECK(panel.format == 0x71 && worst(0, 200, WIDTH, 40) <= 8 && !panel.wrong);
}

/* Bands ready faster and slower than they are sent. */
static void test_buffers(void)
{
	static const unsigned polls[] = { 0, 1, 2, 3, 7, 20 };
	for (unsigned i = 0; i < ARRAY_SIZE(polls); i++) {
		busy_polls = polls[i];
		noise();
		fill_rows(3, 60, 1);
		fill_rows(97, 90, 5);
		band_data_count = 0;
		draw(0, 0, WIDTH, HEIGHT);
		CHECK(worst(0, 0, WIDTH, HEIGHT) <= 8 && !panel.wrong);
		CHECK(!differing(0, 188, WIDTH, HEIGHT - 188) && band_data_count == BANDS);
		for (unsigned j = 0; j + 1 < writes; j++)
			CHECK(windows[j + 1].y - windows[j].y <=
			      (windows[j].format == 0x75 ? RGB565_ROWS : GREY_ROWS));
		/* Runs of their own next to each other, as for two boxes. */
		ui_draw_begin(0, 200, WIDTH, 40);
		for (uint32_t row = 200; row < 240; row += 2)
			for (uint32_t x = 0; x < WIDTH; x += 134)
				for (uint32_t j = 0; j < 2; j++) {
					picture[row + j][x + 5] ^= 0x1234;
					ui_draw_line(row + j, x, 134, &picture[row + j][x]);
				}
		ui_draw_end();
		display_wait_idle();
		CHECK(!differing(0, 200, WIDTH, 40) && !panel.wrong);
	}
	busy_polls = 0;
}

/* Commands by hand in between, and a queue that fails. */
static void test_queue(void)
{
	fill_rows(200, 40, 1);
	queue_runs = 0;
	draw(0, 200, WIDTH, 40);
	CHECK(queue_runs == 5 && pad_is_select && sent(5, 0));
	display_set_brightness(100);
	CHECK(!pad_is_select && !panel.wrong);
	draw(0, 200, WIDTH, 40);
	CHECK(pad_is_select && worst(0, 200, WIDTH, 40) <= 8 && sent(5, 0));
	/* A read too, right after a draw. */
	mode_has(0);
	CHECK(!pad_is_select && panel.command == 0x0a && !panel.wrong);
	draw(0, 200, WIDTH, 40);
	CHECK(pad_is_select && sent(5, 0));

	/* Not used again, and all is drawn again. */
	(void)!display_take_lost();
	failing = 5;
	noise();
	draw(0, 0, WIDTH, HEIGHT);
	CHECK(display_take_lost() && !display_take_lost() && !dcx && errors == 1);
	queue_runs = 0;
	draw(0, 0, WIDTH, HEIGHT);
	CHECK(!queue_runs && !pad_is_select && !differing(0, 0, WIDTH, HEIGHT) && !panel.wrong);
	/* The last band of a draw is only known to have failed later. */
	dcx = true;
	failing = 1;
	draw(0, 200, WIDTH, 4);
	CHECK(display_take_lost() && !dcx && errors == 2);
	dcx = true;
	noise();
	draw(0, 0, WIDTH, HEIGHT);
	CHECK(pad_is_select && !differing(0, 0, WIDTH, HEIGHT) && !panel.wrong);
	dcx = false;
	draw(0, 0, WIDTH, HEIGHT);
	CHECK(!pad_is_select && !differing(0, 0, WIDTH, HEIGHT) && !panel.wrong);
	errors = 0;
}

int main(void)
{
	CHECK(display_init());
	test_colors();
	test_runs();
	CHECK(dcx);
	test_draw();
	test_buffers();
	test_queue();
	CHECK(!dcx);
	test_draw();
	test_buffers();
	CHECK(!timeouts);
	if (failures)
		printf("rm69090_test: %d failures\n", failures);
	else
		printf("rm69090_test: ok\n");
	return failures != 0;
}
