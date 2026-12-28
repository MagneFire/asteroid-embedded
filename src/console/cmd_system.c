#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "display/display.h"
#include "storage/storage.h"
#include "soc/stacks.h"
#include "ui/ui.h"
#include "console.h"
#include "log.h"

static void cmd_status(const char *args)
{
	uint32_t ms = time_ms();
	console_say("uptime %lu.%03lu s\n", ms / 1000, ms % 1000);
	console_say("build %s\n", build_id);
	console_say("board %s (by %s)\n", board->name, board_detected_by);
	if (boot_get_args())
		console_say("bootargs%s\n", boot_get_args());
	console_say("timer ticks %lu\n", timer_ticks());
	console_say("display frames %lu\n", display_get_frames());
	console_say("battery %lu mV\n", batt_read_mv());
	console_say("charger %s\n", batt_read_status());
	console_say("rtc %lu\n", rtc_read());
	for (unsigned i = 0; i < stack_area_count; i++) {
		const struct stack_area *area = &stack_areas[i];
		console_say("stack %s %lu of %lu B\n", area->name, stack_area_get_peak(area),
			    (uint32_t)((uintptr_t)area->top - (uintptr_t)area->bottom));
	}
	console_say("ui heap %lu of %lu B\n", ui_get_heap_peak(), ui_get_heap_size());
}

static void log_out(const char *s, size_t n, void *ctx)
{
	console_write(s, n);
}

/* A sink that takes nothing for this long (a host that stopped reading)
 * ends the command, as a stream's own wait for room does. */
#define STALL_MS 2000

static uint32_t log_pos, log_stop, log_t;

static bool log_more(void)
{
	char buf[512];
	if (!console_is_connected() || console_is_cancelled())
		return false;
	size_t room = console_get_room();
	if (!room)
		return time_ms() - log_t < STALL_MS;
	log_t = time_ms();
	while (room) {
		size_t len =
			log_read(&log_pos, log_stop, buf, room < sizeof buf ? room : sizeof buf);
		if (!len)
			return false;
		console_write(buf, len);
		room -= len;
	}
	return log_pos != log_stop;
}

static void cmd_log(const char *args)
{
	uint32_t n = 20;
	if (*args && !console_parse_num(&args, 10, &n)) {
		console_say_usage();
		return;
	}
	while (*args == ' ')
		args++;
	if (*args) {
		log_grep(args, n, log_out, NULL);
		return;
	}
	log_pos = log_lines_from(n);
	log_stop = log_get_end();
	log_t = time_ms();
	console_continue(log_more);
}

static void cmd_crash(const char *args)
{
	crashlog_command(console_skip_spaces(args), console_say);
}

static void cmd_reboot(const char *args)
{
	reboot_to_bootloader = !strcmp(args, "bootloader");
	console_say("rebooting\n");
	reboot();
}

static void cmd_dload(const char *args)
{
	bool on = !strcmp(args, "on");
	if (!on && strcmp(args, "off")) {
		console_say_usage();
		return;
	}
	int ret = soc_dload_mode(on);
	if (ret)
		console_say("dload: failed (%d)\n", ret);
	else
		console_say("dload: %s\n",
			    on ? "a reset now stops in the memory dump mode" : "off");
}

const struct console_command system_commands[] = {
	{ "status", "", cmd_status },       { "log", "[lines] [pattern]", cmd_log },
	{ "crash", "[clear]", cmd_crash },  { "reboot", "[bootloader]", cmd_reboot },
	{ "dload", "on | off", cmd_dload }, { 0 },
};
