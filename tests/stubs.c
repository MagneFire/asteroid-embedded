/* Host stand-ins for the hardware and log functions the console and adb
 * code call. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "bt/bt.h"
#include "stubs.h"
#include "log.h"
#include "power.h"
#include "settings.h"
#include "storage/storage.h"
#include "ui/ui.h"
#include "display/display.h"
#include "soc/stacks.h"
#include "gpu/draw.h"
#include "console/console.h"
#include "soc/gauge_max17050.h"

const char build_id[] = "hosttest";
static const struct board host_board = { .name = "host", .compatible = "host" };
const struct board *board = &host_board;
const char *board_detected_by = "test";

const char *boot_get_args(void)
{
	return NULL;
}
#ifdef CHIP_H
static const struct qcom_chip host_chip = { .name = "host", .gpios = 117 };
const struct qcom_chip *chip = &host_chip;
#endif
uint32_t stub_ms = 12345, stub_rtc = 1000, stub_brightness;
bool stub_asleep;
jmp_buf *stub_reboot_jmp;
int stub_failures;

uint32_t time_ms(void)
{
	return stub_ms;
}

void delay_ms(uint32_t ms)
{
	stub_ms += ms;
}

uint32_t time_us(void)
{
	return stub_ms * 1000;
}

uint32_t timer_ticks(void)
{
	return 42;
}

uint32_t display_get_frames(void)
{
	return 7;
}

void display_set_brightness(uint8_t level)
{
	stub_brightness = level;
}

void display_active(void)
{
}

int dsi_dcs_write(uint8_t cmd, const uint8_t *params, unsigned n)
{
	return 0;
}

void dsi_low_power(bool on)
{
}

bool display_panel_kept;

void display_sleep(void)
{
	stub_asleep = true;
}

void display_wake(void)
{
	stub_asleep = false;
}

uint32_t batt_read_mv(void)
{
	return 3900;
}

const char *batt_read_status(void)
{
	return "discharging";
}

void light_command(const char *args, say_fn say)
{
	say("light: nothing to tell\n");
}

char stub_mcu_in[64];

static void mcu_in(const char *buf, size_t n)
{
	size_t len = strlen(stub_mcu_in);
	if (len + n < sizeof stub_mcu_in) {
		memcpy(stub_mcu_in + len, buf, n);
		stub_mcu_in[len + n] = 0;
	}
}

static bool mcu_more(void)
{
	return !console_is_cancelled() && console_is_connected();
}

void mcu_command(const char *args, say_fn say)
{
	say("mcu: %s\n", args);
	if (!strcmp(args, "shell")) {
		console_passthrough(mcu_in);
		console_continue(mcu_more);
	}
}

void update_command(const char *args, say_fn say)
{
	say("update: %s\n", args);
}

uint32_t rtc_read(void)
{
	return stub_rtc;
}

uint8_t pmic_read(uint32_t addr)
{
	return 0;
}

void pmic_write(uint32_t addr, uint8_t val)
{
}

int pmic_measure_vadc_raw(uint8_t chan, uint8_t settle)
{
	return 0;
}
const struct battery_driver battery_max17050, battery_pmic_max17050, battery_pm660;
const struct gauge_driver gauge_max17050;

void pm660_gauge_command(const char *args, say_fn say)
{
}

bool gauge_model_load(void)
{
	return false;
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	return -1;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return -1;
}

int spi_init(unsigned qup, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t hz)
{
	return -1;
}

int spi_xfer(unsigned qup, const uint8_t *tx, uint8_t *rx, unsigned n)
{
	return -1;
}

void wcnss_command(const char *args, say_fn say)
{
}

void rtc_write(uint32_t secs)
{
	stub_rtc = secs;
}

bool stub_rtc_invalid;

bool rtc_is_valid(void)
{
	return !stub_rtc_invalid;
}

uint32_t readl(uint32_t a)
{
	return a ^ 0xdeadbeefu;
}

unsigned gpio_get(unsigned n)
{
	return 0;
}

uint32_t gpio_read_raw_config(unsigned gpio)
{
	return 0;
}

void gpio_set(unsigned n, unsigned v)
{
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	return 0;
}

int regulator_disable(uint32_t regulator)
{
	return 0;
}

int bt_start(const uint8_t *bdaddr, struct bt_info *info)
{
	memset(info, 0, sizeof *info);
	info->failed = "host test";
	return -1;
}

void bt_stop(void)
{
}

bool bt_is_running(void)
{
	return false;
}

int bt_host_start(void)
{
	return -1;
}

void bt_host_stop(void)
{
}

int bt_store_clear(void)
{
	return -1;
}

__attribute__((weak)) void haptics_play(const uint16_t *on_off_ms, unsigned n)
{
}

__attribute__((weak)) bool haptics_is_busy(void)
{
	return false;
}

__attribute__((weak)) void haptics_set_ticks(bool enabled)
{
}

__attribute__((weak)) void ui_set_timer(uint32_t ms, uint32_t set_ms, bool running)
{
}

__attribute__((weak)) void ui_set_stopwatch(uint32_t ms, bool running)
{
}

__attribute__((weak)) void ui_set_ringing(int ringing)
{
}

__attribute__((weak)) void ui_set_laps(const uint32_t *ms, uint32_t n)
{
}

void ui_set_alarms(const struct ui_alarm *alarms, uint32_t n)
{
}

int speaker_probe(uint16_t *rev)
{
	return -1;
}

void cpu_clock_set_mode(enum cpu_clock_mode mode)
{
}

void cpu_clock_set_idle(bool enabled)
{
}

bool cpu_clock_is_slow(void)
{
	return false;
}

void power_request(bool sleep)
{
	stub_asleep = sleep;
}

bool stub_keep_awake;

void power_keep_awake(bool on)
{
	stub_keep_awake = on;
}

void power_peek(const char *cause, bool light)
{
}

static bool cinema_stub;

bool power_is_cinema_on(void)
{
	return cinema_stub;
}

void power_set_cinema(bool enabled)
{
	cinema_stub = enabled;
}

void power_ambient_redraw(void)
{
}

static enum off_wrist_state wrist_forced_stub = OFF_WRIST_AUTO;
static uint32_t wrist_idle_stub, wrist_deep_stub;

void power_off_wrist_status(say_fn say)
{
	say("off-wrist: forced %d idle %lu deep %lu\n", wrist_forced_stub,
	    (unsigned long)wrist_idle_stub, (unsigned long)wrist_deep_stub);
}

void power_off_wrist_force(enum off_wrist_state state)
{
	wrist_forced_stub = state;
}

void power_off_wrist_timeouts(uint32_t idle_ms, uint32_t deep_ms)
{
	wrist_idle_stub = idle_ms;
	wrist_deep_stub = deep_ms;
}

void power_set_charger_aod_ms(uint32_t limit_ms)
{
	(void)limit_ms;
}

int32_t power_peek_tilt_light(struct tilt_light *light)
{
	*light = (struct tilt_light){ 0 };
	return -1;
}

void power_tilt_light_fix(const struct tilt_light *b)
{
}

bool power_has_tilt_light(void)
{
	return false;
}

void light_start(void)
{
}

void light_keep(bool powered)
{
}

int32_t light_finish(void)
{
	return -1;
}

void cpu_idle_limit(enum idle_level level)
{
}

static int stub_settings[SETTINGS] = { [SETTING_AOD] = 1 };

int setting_get(enum setting s)
{
	return stub_settings[s];
}

void setting_set(enum setting s, int v)
{
	stub_settings[s] = v;
}

const char *setting_get_name(enum setting setting)
{
	return "x";
}

void settings_changed(void)
{
}

void settings_flush(void)
{
}

void hub_status(say_fn say)
{
}

int hub_set_mode(unsigned code)
{
	return -1;
}

bool hub_has_timepiece(void)
{
	return false;
}

bool hub_has_screen(void)
{
	return false;
}

bool hub_has_compass(void)
{
	return false;
}

void hub_compass_set_enabled(bool enabled)
{
}

int hub_get_heading(float *degrees)
{
	return -1;
}

bool hub_is_walking(void)
{
	return false;
}

bool hub_pressure_start(void)
{
	return false;
}

bool hub_take_pressure(int32_t *pressure)
{
	return false;
}

unsigned stub_restart_cancels;

void action_bluetooth_cancel_restart(void)
{
	stub_restart_cancels++;
}

void action_setting_toggled(int s)
{
}

int hub_send(const uint8_t *p, unsigned n)
{
	return -1;
}

void hub_set_time(void)
{
}

void hands_set_time(void)
{
}

void hands_aside(bool aside)
{
}

void hands_move(uint8_t minute, uint8_t hour, uint8_t opts)
{
}

void hands_move_one(uint8_t hand, uint8_t pos, uint8_t opts)
{
}

void hands_calibrate(uint8_t hand, bool ccw, uint8_t steps)
{
}

void hands_status(say_fn say)
{
}

int hub_raw(uint8_t bank, uint8_t offset, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return -1;
}

int hub_power_management(bool on)
{
	return -1;
}

char stub_hub_option[32];
uint32_t stub_hub_option_v;

int hub_option(const char *name, uint32_t v)
{
	snprintf(stub_hub_option, sizeof stub_hub_option, "%s", name);
	stub_hub_option_v = v;
	return strncmp(name, "steps_", 6) ? -1 : 0;
}

void touch_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
}

void screenshot_to_file(int layer)
{
}

uint32_t stub_repaints;

void ui_repaint(uint32_t panel, bool gpu)
{
	stub_repaints++;
}

char stub_notify[1024];

/* Not snprintf: the firmware's, which the tests link, has no %.*s. */
void notify_feed(const uint8_t *p, unsigned n)
{
	if (n >= sizeof stub_notify)
		n = sizeof stub_notify - 1;
	memcpy(stub_notify, p, n);
	stub_notify[n] = 0;
}

void media_write(uint16_t chr, const uint8_t *p, unsigned n)
{
}

void bt_host_set_params(const struct bt_params *params)
{
	(void)params;
}

void bt_host_get_params(struct bt_params *p)
{
	memset(p, 0, sizeof *p);
}

void bt_host_set_adv_interval(uint16_t min_ms, uint16_t max_ms)
{
}

void uart_get_stats(unsigned uart, struct uart_stats *stats)
{
	memset(stats, 0, sizeof *stats);
}

void bt_host_get_status(struct bt_status *status)
{
	memset(status, 0, sizeof *status);
	status->store = "none";
	status->next_ms = UINT32_MAX;
}

int bt_addr_load(uint8_t addr[6])
{
	return -1;
}

int bt_addr_get(uint8_t addr[6])
{
	return -1;
}

void bt_addr_from_tree(const char *s, unsigned n)
{
}

int bt_addr_save(const uint8_t addr[6])
{
	return -1;
}

struct fb fb;

__attribute__((weak)) void ui_touch(uint32_t panel, int kind, int x, int y)
{
}

__attribute__((weak)) void ui_scroll(uint32_t panel, int x, int y, int dy, int steps)
{
}

__attribute__((weak)) bool ui_is_modal(void)
{
	return false;
}

__attribute__((weak)) void ui_app_peek(int px)
{
}

__attribute__((weak)) void ui_app_peek_end(bool back)
{
}

__attribute__((weak)) int ui_get_app_depth(void)
{
	return 0;
}

__attribute__((weak)) void ui_set_screen(unsigned panel)
{
}

__attribute__((weak)) bool ui_has_panel(unsigned panel)
{
	return true;
}

__attribute__((weak)) unsigned ui_get_launcher_edges(void)
{
	return 0;
}

__attribute__((weak)) unsigned ui_get_notes_edges(void)
{
	return 0;
}

__attribute__((weak)) void ui_set_app(int app)
{
}

__attribute__((weak)) int ui_get_open_app(void)
{
	return -1;
}

__attribute__((weak)) int ui_get_page(unsigned i, bool *sideways)
{
	return -1;
}

__attribute__((weak)) void ui_hide_notification(void)
{
}

__attribute__((weak)) void ui_show_low_battery(void)
{
}

__attribute__((weak)) void ui_hide_low_battery(void)
{
}

__attribute__((weak)) void ui_dismiss_popup(void)
{
}

__attribute__((weak)) void ui_slept(void)
{
}

__attribute__((weak)) void *gpu_alloc(uint32_t size, uint32_t align)
{
	return NULL;
}

__attribute__((weak)) void gpu_draw_layer_at(uint32_t tex_addr, uint32_t width, uint32_t height,
					     uint32_t pitch_bytes, int x, int y, float alpha)
{
}

__attribute__((weak)) void gpu_draw_layer_round(uint32_t tex_addr, uint32_t width, uint32_t height,
						uint32_t pitch_bytes, int x, int y, float alpha)
{
}

__attribute__((weak)) void gpu_draw_layer_parts(uint32_t tex_addr, uint32_t width, uint32_t height,
						uint32_t pitch_bytes, int x, int y, float alpha,
						const struct gpu_rect *parts, unsigned n)
{
}

int soc_dload_mode(bool on)
{
	return -1;
}

void reboot(void)
{
	if (stub_reboot_jmp)
		longjmp(*stub_reboot_jmp, 1);
	fprintf(stderr, "unexpected reboot\n");
	abort();
}

void log_puts(const char *s)
{
	fputs(s, stderr);
}

unsigned stub_logs;

void log_printf(const char *fmt, ...)
{
	stub_logs++;
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	fputs(buf, stderr);
}

void log_grep(const char *pat, unsigned lines, void (*out)(const char *s, size_t n, void *ctx),
	      void *ctx)
{
}

static const char stub_log[] = "line one\nline two\nline three\n";

uint32_t log_get_end(void)
{
	return sizeof stub_log - 1;
}

uint32_t log_lines_from(unsigned lines)
{
	uint32_t i = sizeof stub_log - 1;
	for (unsigned seen = 0; lines && i > 0; i--)
		if (stub_log[i - 1] == '\n' && i < sizeof stub_log - 1 && ++seen == lines)
			return i;
	return lines ? 0 : i;
}

size_t log_read(uint32_t *pos, uint32_t end, char *buf, size_t max)
{
	size_t n = 0;
	while (n < max && *pos < end)
		buf[n++] = stub_log[(*pos)++];
	return n;
}

static struct emmc_info stub_emmc;
static struct store_info stub_store;

int emmc_init(bool fast)
{
	return -1;
}

const struct emmc_info *emmc_get_card(void)
{
	return &stub_emmc;
}

int emmc_read(uint32_t lba, uint32_t n, void *buf)
{
	return -1;
}

int emmc_part_scan(void)
{
	return -1;
}

unsigned emmc_part_get_count(void)
{
	return 0;
}

const struct emmc_part *emmc_part_get(unsigned i)
{
	return NULL;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	return -1;
}

int storage_mount(void)
{
	return -1;
}

struct ext4 *storage_get_userdata(void)
{
	return NULL;
}

struct ext4 *storage_get_rootfs(void)
{
	return NULL;
}

const char *storage_get_rootfs_where(void)
{
	return "not mounted";
}

struct ext4 *storage_resolve(const char *path, const char **rest)
{
	return NULL;
}

int ext4_lookup(struct ext4 *fs, const char *path, struct ext4_inode *in)
{
	return -1;
}

int ext4_read(struct ext4 *fs, const struct ext4_inode *in, uint64_t off, void *buf, uint32_t len)
{
	return -1;
}

int ext4_list(struct ext4 *fs, const struct ext4_inode *dir, ext4_dir_fn fn, void *ctx)
{
	return -1;
}

const char *ext4_strerror(int err)
{
	return "error";
}

int store_open(void)
{
	return -1;
}

const struct store_info *store_get_info(void)
{
	return &stub_store;
}

int store_read(uint32_t off, void *buf, uint32_t len)
{
	return -1;
}

int store_write(uint32_t off, const void *buf, uint32_t len)
{
	return -1;
}

__attribute__((weak)) int kv_get(const char *key, void *buf, unsigned size)
{
	return -1;
}

__attribute__((weak)) int kv_set(const char *key, const void *val, unsigned len)
{
	return -1;
}

__attribute__((weak)) int kv_del(const char *key)
{
	return -1;
}

int kv_each(kv_each_fn fn, void *ctx)
{
	return -1;
}

uint32_t kv_get_seq(void)
{
	return 0;
}

void crashlog_command(const char *args, void (*say)(const char *fmt, ...))
{
}

void prof_start(uint32_t samples)
{
}

void prof_report(say_fn say)
{
}

void frame_busy(uint32_t now)
{
}

bool frame_is_busy(void)
{
	return false;
}

void frame_trace_start(unsigned frames)
{
}

void frame_trace_report(say_fn say)
{
}

void frame_bands(int mode)
{
}

int frame_get_bands(void)
{
	return 0;
}

bool paint_overlap_is_enabled(void)
{
	return false;
}

__attribute__((weak)) void paint_wait(void)
{
}

static uint32_t stub_stack[64];
const struct stack_area stack_areas[] = { { "main", stub_stack, stub_stack + 64 } };
const unsigned stack_area_count = 1;

uint32_t stack_area_get_peak(const struct stack_area *area)
{
	return 64;
}

uint32_t ui_get_heap_peak(void)
{
	return 1000;
}

uint32_t ui_get_heap_size(void)
{
	return 4096;
}
