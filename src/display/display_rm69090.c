/* The RM69090 AMOLED panel on SPI, with a data/command line: a command
 * byte with the line low, its parameters with it high, the chip select
 * held across both. There is no frame buffer: the UI hands over lines of
 * RGB565 as it renders them (ui_draw_*). Bands of up to eight rows go out
 * as a window each, after the panel's tearing signal: at 8 bits a pixel
 * where they have no colour, as RGB565 where they do. The IOM sends one
 * band while one waits and one fills. The panel takes its brightness as a
 * command. The light sensor under the panel sees each line too, for the
 * screen's own light. */
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"
#include "display/pixel_pack.h"
#include "display/rm69090_id.h"
#include "sensors/tsl258x.h"
#include "ui/ui.h"
#include "detect.h"

#define DCS_POWER_MODE  0x0a
#define DCS_SLEEP_IN    0x10
#define DCS_SLEEP_OUT   0x11
#define DCS_DISPLAY_OFF 0x28
#define DCS_DISPLAY_ON  0x29
#define DCS_COLUMNS     0x2a
#define DCS_ROWS        0x2b
#define DCS_WRITE       0x2c
#define DCS_TEAR_ON     0x35
#define DCS_IDLE_OFF    0x38
#define DCS_IDLE_ON     0x39
#define DCS_PIXELS      0x3a
#define DCS_BRIGHTNESS  0x51
#define PIXELS_GREY     0x71
#define PIXELS_RGB565   0x75
#define MODE_SLEEP_OUT  BIT(4)
#define MODE_DISPLAY_ON BIT(2)
#define TE_WAIT_MS      25
#define GREY_ROWS       8
#define RGB565_ROWS     (GREY_ROWS / 2)
#define BAND_BYTES      (402 * GREY_ROWS)
#define BANDS           3
/* Reads take a clock of at least 300 ns with its data up to 120 ns after
 * the falling edge; at 48 MHz the rising edge samples the bit before.
 * 0 reads at the write rate. */
#define READ_HZ 1500000u

#define BUS (board->panel.spi_bus)
#define CS  (board->panel.spi_cs)
#define DC  (board->panel.dc_gpio)
/* Pad 46, the D/C line of both watches, is also the unused CE0 of IOM5. */
#define DC_SELECT_FUNC 1
#define DC_SELECT_PAD  (PAD_NCE(2) | PAD_STRONG)
#define DC_SELECT      0

struct fb fb;

static uint8_t buffers[BANDS][BAND_BYTES] __attribute__((aligned(4)));
static unsigned fill;
static bool panel_on, panel_asleep, idle, lost, lent, powered;
static uint8_t level = 0xff;
static uint32_t frames, waits, timeouts, errors, errors_told;
static enum rm69090_framing framing;
static void (*idle_hook)(void);

/* Rows of one window. */
static struct band {
	uint8_t *out;
	uint16_t x, y, w, rows;
	bool grey;
} filling, waiting;

/* The IOM keeps driving the D/C pad after a queue, until the next command
 * outside of one. */
static bool dcx = true, queueing, dc_is_select;

/* 0 until sent in this draw. */
static uint8_t sent_pixels;
static uint16_t sent_x, sent_w;

void display_set_idle_hook(void (*fn)(void))
{
	idle_hook = fn;
}

uint32_t display_get_timeouts(void)
{
	return timeouts;
}

uint32_t display_get_frames(void)
{
	return frames;
}

uint32_t display_get_waits(void)
{
	return waits;
}

uint32_t *display_get_backbuffer(void)
{
	return NULL;
}

void display_splash_size(uint32_t *w, uint32_t *h)
{
	*w = *h = 0;
}

void display_flip(void)
{
}

static void dc_low(void)
{
	gpio_set(DC, 0);
	if (dc_is_select)
		gpio_config(DC, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 4);
	dc_is_select = false;
}

static int command(uint8_t cmd, const uint8_t *params, unsigned len)
{
	if (queueing)
		return iom_queue_write(BUS, CS, cmd, params, len);
	dc_low();
	int ret = iom_spi_write(BUS, CS, &cmd, 1, len != 0);
	gpio_set(DC, 1);
	if (!ret && len)
		ret = iom_spi_write(BUS, CS, params, len, false);
	if (ret)
		errors++;
	return ret;
}

/* A command's one-byte reply, after it on the same select. */
static int query(uint8_t cmd, uint8_t raw[2])
{
	if (READ_HZ)
		iom_spi_set_hz(BUS, READ_HZ, board->panel.spi_mode);
	dc_low();
	int ret = iom_spi_write(BUS, CS, &cmd, 1, true);
	gpio_set(DC, 1);
	if (!ret)
		ret = iom_spi_read(BUS, CS, raw, 2, false);
	if (READ_HZ)
		iom_spi_set_hz(BUS, board->panel.spi_hz, board->panel.spi_mode);
	return ret;
}

static int query_byte(uint8_t cmd, uint8_t *v)
{
	uint8_t raw[2];
	int ret = query(cmd, raw);
	*v = rm69090_byte(raw, framing);
	return ret;
}

/* The panel can have got any part of the queue. */
static void queue_failed(void)
{
	errors++;
	dcx = false;
	iom_queue_drop();
	sent_pixels = 0;
	sent_w = 0;
	lost = true;
	log_printf("display: the SPI command queue failed, now off\n");
}

static void settle(void)
{
	if (!iom_spi_wait(BUS))
		return;
	if (dcx)
		queue_failed();
	else
		errors++;
}

int dsi_dcs_write(uint8_t cmd, const uint8_t *params, unsigned n)
{
	if (!panel_on)
		return -ENODEV;
	settle();
	return command(cmd, params, n);
}

void dsi_low_power(bool on)
{
}

bool display_panel_kept = true;

static void run(const struct dcs_step *s, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		command(s[i].cmd, s[i].data, s[i].len);
		if (s[i].delay_ms)
			delay_ms(s[i].delay_ms);
	}
}

static void power(bool on)
{
	powered = on;
	for (unsigned i = 0; i < ARRAY_SIZE(board->panel.enable_gpio); i++)
		if (board->panel.enable_gpio[i]) {
			gpio_set(board->panel.enable_gpio[i], on);
			gpio_config(board->panel.enable_gpio[i], 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		}
}

static void power_on(void)
{
	gpio_set(DC, 0);
	gpio_config(DC, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 4);
	gpio_set(board->panel.reset_gpio, 0);
	gpio_config(board->panel.reset_gpio, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_config(board->panel.te_gpio, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	power(true);
	delay_ms(12);
	gpio_set(board->panel.reset_gpio, 1);
	delay_ms(12);
}

static void init_table(void)
{
	run(board->panel.power_on_steps, board->panel.on_n);
	command(DCS_PIXELS, (const uint8_t[]){ PIXELS_RGB565 }, 1);
	command(DCS_BRIGHTNESS, &level, 1);
	panel_on = true;
	idle = false;
	lost = true;
}

static void start(void)
{
	power_on();
	init_table();
}

static void stop(void)
{
	settle();
	if (idle) {
		command(DCS_IDLE_OFF, NULL, 0);
		idle = false;
	}
	if (display_panel_kept) {
		uint8_t zero = 0;
		command(DCS_BRIGHTNESS, &zero, 1);
	}
	command(DCS_DISPLAY_OFF, NULL, 0);
	command(DCS_SLEEP_IN, NULL, 0);
	delay_ms(125);
	if (!display_panel_kept) {
		gpio_set(board->panel.reset_gpio, 0);
		power(false);
	}
	panel_on = false;
}

/* The AP's display driver can power the panel down under us, on a
 * charger event: one no longer out of sleep with its display on starts
 * over. Only trusted once a read has been seen to work. */
static bool reads_work;

static bool mode_has(uint8_t bits)
{
	uint8_t mode;
	settle();
	return !query_byte(DCS_POWER_MODE, &mode) && mode != 0xff && (mode & bits) == bits;
}

/* The replies to DA, DB and DC, for telling the panels apart; 0 for any
 * not read. */
static void read_id(uint8_t raw[3][2])
{
	for (unsigned i = 0; i < 3; i++)
		if (query((uint8_t)(0xda + i), raw[i]))
			raw[i][0] = raw[i][1] = 0;
}

static void let_go(unsigned pad)
{
	if (pad)
		gpio_config(pad, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
}

static void let_go_lines(void)
{
	iom_stop(BUS);
	dc_is_select = false;
	let_go(DC);
	let_go(board->panel.te_gpio);
	let_go(board->panel.reset_gpio);
	for (unsigned i = 0; i < ARRAY_SIZE(board->panel.spi_pads); i++)
		let_go(board->panel.spi_pads[i]);
}

/* At the start the enables are let go of rather than driven low: the
 * AP's panel is on. */
static void let_go_all(void)
{
	let_go_lines();
	for (unsigned i = 0; i < ARRAY_SIZE(board->panel.enable_gpio); i++)
		let_go(board->panel.enable_gpio[i]);
}

void display_start_lent(void)
{
	lent = true;
}

static void window(uint16_t x, uint16_t y, uint16_t w, uint16_t h);

/* Pad 12 is the 46 mm panel's second enable and the 41 mm touch supply.
 * The 46 mm table, used until the ID is read, drives it high, as stock
 * does on both. */
static bool start_detect(uint8_t raw[3][2])
{
	power_on();
	read_id(raw);
	const struct board *was = board;
	bool asleep_read = board_by_panel_id(raw, &framing);
	if (!asleep_read) {
		/* A panel that answers only out of sleep: the 46 mm table,
		 * dark, and the ID once more. */
		uint8_t keep = level;
		level = 0;
		init_table();
		level = keep;
		read_id(raw);
	}
	framing = board_detect_panel(raw);
	if (asleep_read)
		init_table();
	else if (board != was)
		start();
	else
		command(DCS_BRIGHTNESS, &level, 1);
	return asleep_read;
}

/* Lent at the start with no size kept, the size is read once the panel
 * is the watch's. The UI has the size of the 46 mm watch by then, so a
 * 41 mm panel needs a boot of its own, which now starts with the
 * panel. */
static bool unread;

static void start_unread(void)
{
	uint8_t raw[3][2];
	const struct board *was = board;
	unread = false;
	start_detect(raw);
	if (board != was) {
		log_printf("display: the panel is %ux%u, starting again for its size\n",
			   board->panel.width, board->panel.height);
		reboot();
	}
}

bool display_init(void)
{
	if (!board->panel.spi_hz ||
	    (!lent && iom_spi_init(BUS, board->panel.spi_hz, board->panel.spi_mode))) {
		log_printf("display: no SPI panel\n");
		return false;
	}
	fb.stride = 0;
	fb.buf[0] = fb.buf[1] = NULL;
	if (lent) {
		unread = !board_detect_kept();
		fb.width = board->panel.width;
		fb.height = fb.panel_height = board->panel.height;
		let_go_all();
		panel_asleep = true;
		log_printf("display: %lux%lu on spi%u, left to the AP\n", fb.width, fb.height, BUS);
		return true;
	}
	uint32_t t0 = time_ms();
	uint8_t raw[3][2];
	bool asleep_read = start_detect(raw);
	fb.width = board->panel.width;
	fb.height = fb.panel_height = board->panel.height;
	reads_work = mode_has(MODE_SLEEP_OUT);
	panel_asleep = false;
	log_printf(
		"display: %lux%lu on spi%u at %lu Hz, id read %02x%02x %02x%02x %02x%02x at %lu Hz %s, reads %s, "
		"up in %lu ms\n",
		fb.width, fb.height, BUS, board->panel.spi_hz, raw[0][0], raw[0][1], raw[1][0],
		raw[1][1], raw[2][0], raw[2][1], READ_HZ ? READ_HZ : board->panel.spi_hz,
		asleep_read ? "in sleep" : "after the 46 mm table", reads_work ? "work" : "fail",
		time_ms() - t0);
	return true;
}

/* A box that takes longer on the wire than one scan tears wherever it
 * starts, so only a smaller one is worth the wait. A fifth is left for
 * the gaps between bands. The box is counted at 8 bits a
 * pixel, so one with a lot of colour can still tear. */
static bool te_wanted(uint32_t w, uint32_t h)
{
	uint32_t scan_px = board->panel.refresh_hz ?
				   board->panel.spi_hz / 8 / board->panel.refresh_hz :
				   UINT32_MAX;
	return w * h <= scan_px / 5 * 4;
}

/* The tearing line goes high as the panel starts its blanking. */
static void wait_te(void)
{
	uint32_t t0 = time_ms();
	while (gpio_get(board->panel.te_gpio))
		if (time_ms() - t0 > TE_WAIT_MS)
			goto late;
	while (!gpio_get(board->panel.te_gpio)) {
		if (time_ms() - t0 > TE_WAIT_MS)
			goto late;
		if (idle_hook)
			idle_hook();
	}
	waits++;
	return;
late:
	timeouts++;
}

static void send_range(uint8_t cmd, uint32_t first, uint32_t count)
{
	uint32_t end = first + count - 1;
	command(cmd,
		(const uint8_t[]){ (uint8_t)(first >> 8), (uint8_t)first, (uint8_t)(end >> 8),
				   (uint8_t)end },
		4);
}

static void window(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
	send_range(DCS_COLUMNS, x + board->panel.col_offset, w);
	send_range(DCS_ROWS, y, h);
}

static void start_write(const void *data, unsigned len)
{
	uint8_t cmd = DCS_WRITE;
	dc_low();
	iom_spi_write(BUS, CS, &cmd, 1, true);
	gpio_set(DC, 1);
	if (iom_spi_write_start(BUS, CS, data, len, false))
		errors++;
}

static void run_queue(void)
{
	settle();
	if (!dcx)
		return;
	if (!dc_is_select)
		pad_config(DC, DC_SELECT_FUNC, DC_SELECT_PAD);
	dc_is_select = true;
	if (iom_queue_run(BUS, DC_SELECT))
		queue_failed();
}

/* As a window to the panel's bottom, ended early. */
static void send_waiting(void)
{
	if (!waiting.rows)
		return;
	uint32_t bytes = waiting.w * waiting.rows * (waiting.grey ? 1u : 2u);
	uint8_t pixels = waiting.grey ? PIXELS_GREY : PIXELS_RGB565;
	if (!dcx)
		settle();
	queueing = dcx;
	if (pixels != sent_pixels)
		command(DCS_PIXELS, &pixels, 1);
	if (waiting.x != sent_x || waiting.w != sent_w)
		send_range(DCS_COLUMNS, waiting.x + board->panel.col_offset, waiting.w);
	send_range(DCS_ROWS, waiting.y, fb.height - waiting.y);
	sent_pixels = pixels;
	sent_x = waiting.x;
	sent_w = waiting.w;
	if (queueing) {
		queueing = false;
		iom_queue_write(BUS, CS, DCS_WRITE, waiting.out, bytes);
		run_queue();
	} else
		start_write(waiting.out, bytes);
	waiting.rows = 0;
}

static void hand_over(uint16_t rows)
{
	send_waiting();
	waiting = filling;
	waiting.rows = rows;
	if (!iom_spi_is_busy(BUS))
		send_waiting();
	fill = (fill + 1) % BANDS;
	filling.out = buffers[fill];
	filling.y = (uint16_t)(filling.y + rows);
	filling.rows = (uint16_t)(filling.rows - rows);
}

static void finish_band(void)
{
	if (filling.rows)
		hand_over(filling.rows);
	filling.grey = true;
}

/* A window starts on an even row, so the last of an odd number of grey
 * rows is not sent with the others. */
static void use_colors(void)
{
	uint16_t odd = filling.rows % 2, even = (uint16_t)(filling.rows - odd);
	const uint8_t *greys = filling.out + even * filling.w;
	if (even)
		hand_over(even);
	pack_grey_as_rgb565(filling.out, greys, odd * filling.w);
	filling.grey = false;
}

/* From the UI: what it is about to draw. Lines outside the box, or not
 * the next one down in it, start a window of their own. */
void ui_draw_begin(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
	if (!panel_on || panel_asleep) {
		lost = true;
		return;
	}
	settle();
	if (te_wanted(w, h))
		wait_te();
	filling = waiting = (struct band){ 0 };
	sent_pixels = 0;
	sent_w = 0;
}

/* The panel only takes windows of an even start and width. */
void ui_draw_line(uint32_t y, uint32_t x, uint32_t w, const uint16_t *px)
{
	if (!panel_on || panel_asleep || !w || x + w > fb.width || y >= fb.height || ((x | w) & 1))
		return;
	if (x != filling.x || w != filling.w || y != (uint32_t)filling.y + filling.rows) {
		finish_band();
		filling = (struct band){
			.out = buffers[fill],
			.x = (uint16_t)x,
			.y = (uint16_t)y,
			.w = (uint16_t)w,
			.grey = true,
		};
	}
	tsl258x_crop_line(y, x, w, px);
	if (waiting.rows && !iom_spi_is_busy(BUS))
		send_waiting();
	uint32_t before = filling.rows * w;
	if (filling.grey && !pack_grey(filling.out + before, px, w)) {
		use_colors();
		before = filling.rows * w;
	}
	if (!filling.grey)
		pack_rgb565(filling.out + before * 2, px, w);
	filling.rows++;
	if (filling.rows == (filling.grey ? GREY_ROWS : RGB565_ROWS))
		finish_band();
}

void ui_draw_end(void)
{
	if (!panel_on || panel_asleep)
		return;
	finish_band();
	send_waiting();
	frames++;
}

void display_wait_idle(void)
{
	settle();
}

bool display_take_lost(void)
{
	if (!panel_on || panel_asleep || !lost)
		return false;
	lost = false;
	return true;
}

void display_set_brightness(uint8_t value)
{
	level = value;
	if (panel_on && !panel_asleep) {
		settle();
		command(DCS_BRIGHTNESS, &level, 1);
	}
}

uint8_t display_get_brightness(void)
{
	return level;
}

bool display_is_showing(void)
{
	return panel_on && !panel_asleep && !lent;
}

void display_set_backlight_code(uint8_t code)
{
	if (panel_on && !panel_asleep) {
		settle();
		command(DCS_BRIGHTNESS, &code, 1);
	}
}

void display_sleep(void)
{
	if (panel_on)
		stop();
	panel_asleep = true;
	if (errors != errors_told) {
		log_printf("display: %lu SPI errors so far\n", errors);
		errors_told = errors;
	}
}

/* On, but dark until display_show, so a new picture is there first. */
void display_wake_hidden(void)
{
	if (panel_on && !lent && reads_work && !mode_has(MODE_SLEEP_OUT | MODE_DISPLAY_ON)) {
		log_printf("display: panel was turned off, starting it again\n");
		panel_on = false;
		powered = false;
	}
	if (!panel_on && !lent) {
		if (powered && reads_work && !mode_has(0))
			powered = false;
		uint8_t keep = level;
		level = 0;
		if (unread)
			start_unread();
		else if (powered)
			init_table();
		else
			start();
		level = keep;
	}
	panel_asleep = false;
}

void display_show(void)
{
	if (!panel_on)
		return;
	settle();
	command(DCS_BRIGHTNESS, &level, 1);
	command(DCS_DISPLAY_ON, NULL, 0);
}

void display_wake(void)
{
	display_wake_hidden();
	display_show();
}

/* Idle mode: eight colours, scanned more slowly, for the always-on
 * face. */
void display_set_idle(bool enabled)
{
	if (!panel_on || enabled == idle)
		return;
	settle();
	command(enabled ? DCS_IDLE_ON : DCS_IDLE_OFF, NULL, 0);
	idle = enabled;
}

bool display_rest(void)
{
	settle();
	return true;
}

void display_active(void)
{
}

/* As the vendor's firmware hands the panel back: the AP's pixel format,
 * and C4 00 against the C4 80 of the start. */
static const struct dcs_step handback[] = {
	{ DCS_PIXELS, 1, 0, { 0x77 } },
	{ DCS_TEAR_ON, 1, 0, { 0x00 } },
	{ 0xc4, 1, 0, { 0x00 } },
};

/* Idle mode and the last window are ours, not the vendor's: undone
 * first. */
void display_lend(void)
{
	if (lent)
		return;
	lent = true;
	settle();
	if (panel_on) {
		command(DCS_IDLE_OFF, NULL, 0);
		idle = false;
		window(0, 0, (uint16_t)fb.width, (uint16_t)fb.height);
		run(handback, ARRAY_SIZE(handback));
	}
	power(false);
	let_go_lines();
	panel_on = false;
	panel_asleep = true;
}

void display_reclaim(void)
{
	if (!lent)
		return;
	lent = false;
	for (const struct board_mcu_pad *p = board->mcu_pads; p && p->func != 0xff; p++)
		for (unsigned i = 0; i < ARRAY_SIZE(board->panel.spi_pads); i++)
			if (p->pad == board->panel.spi_pads[i])
				pad_set(p);
	iom_spi_init(BUS, board->panel.spi_hz, board->panel.spi_mode);
}

/* No frame buffer to draw the console into. */
void fbcon_init(void)
{
}

void fbcon_draw(uint32_t *buf)
{
}

void fbcon_set_overlay(bool on)
{
}

void fbcon_puts(const char *s)
{
}

void fbcon_printf(const char *fmt, ...)
{
}
