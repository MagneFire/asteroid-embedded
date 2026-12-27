#include <string.h>
#include "asteroid.h"
#include "display/display.h"
#include "sensors/hub.h"
#include "power.h"
#include "console.h"

static void cmd_bright(const char *args)
{
	uint32_t v;
	if (!console_parse_num(&args, 10, &v) || v > 255) {
		console_say("usage: bright <0-255>\n");
		return;
	}
	display_set_brightness((uint8_t)v);
}

/* dcs <cmd> [<byte>...]: one DCS write to the panel, in hex, to try a
 * panel's commands without a new image. */
static void cmd_dcs(const char *args)
{
	uint8_t b[24];
	unsigned n = 0;
	uint32_t v;
	if (!strncmp(args, "lp ", 3) && (!strcmp(args + 3, "on") || !strcmp(args + 3, "off"))) {
		bool on = !strcmp(args + 3, "on");
		display_active();
		dsi_low_power(on);
		console_say("dcs: commands in %s\n",
			    on || board->panel.lp_all ? "low power mode" : "high speed mode");
		return;
	}
	if (!strncmp(args, "keep ", 5) && (!strcmp(args + 5, "on") || !strcmp(args + 5, "off"))) {
		display_panel_kept = !strcmp(args + 5, "on");
		console_say("dcs: panel %s while the screen is off\n",
			    display_panel_kept ? "kept on" : "switched off");
		return;
	}
	while (*console_skip_spaces(args) && n < sizeof b && console_parse_num(&args, 16, &v) &&
	       v <= 0xff)
		b[n++] = (uint8_t)v;
	if (!n || *console_skip_spaces(args)) {
		console_say("usage: dcs <cmd> [<byte>...], in hex, at most %u bytes\n",
			    (unsigned)sizeof b - 1);
		return;
	}
	display_active();
	int ret = dsi_dcs_write(b[0], b + 1, n - 1);
	console_say("dcs %02x, %u bytes: %d\n", b[0], n - 1, ret);
}

/* backlight [peek | auto | <brightness> <pixel> white|red | lux [off]]:
 * the tilt light's last reading, a peek with it, or a fixed
 * light for every peek; lux reads the sensor, whatever the screen shows,
 * -1 until its first reading. */
static void cmd_backlight(const char *args)
{
	struct tilt_light b;
	uint32_t dbv, pixel;
	if (!power_has_tilt_light()) {
		console_say("backlight: only behind a hub's display or hands\n");
		return;
	}
	if (!strcmp(args, "peek")) {
		power_peek("console", true);
	} else if (!strcmp(args, "auto")) {
		power_tilt_light_fix(NULL);
	} else if (!strncmp(args, "lux", 3) && !board->light) {
		console_say("backlight: no light sensor\n");
		return;
	} else if (!strcmp(args, "lux")) {
		light_keep(true);
		light_start();
		console_say("lux %ld\n", (long)light_finish());
		return;
	} else if (!strcmp(args, "lux off")) {
		light_keep(false);
		return;
	} else if (*args) {
		if (!console_parse_num(&args, 10, &dbv) || dbv > 255 ||
		    !console_parse_num(&args, 10, &pixel) || pixel > 255 ||
		    (strcmp(args, " white") && strcmp(args, " red"))) {
			console_say(
				"usage: backlight [peek | auto | <brightness> <pixel> white|red | lux [off]]\n");
			return;
		}
		b = (struct tilt_light){ .dbv = (uint8_t)dbv,
					 .pixel = (uint8_t)pixel,
					 .red = !strcmp(args, " red") };
		power_tilt_light_fix(&b);
	}
	int32_t lux = power_tilt_light_seen(&b);
	console_say("last %ld lux: %u/%u %s\n", (long)lux, b.dbv, b.pixel, b.red ? "red" : "white");
}

static void cmd_light(const char *args)
{
	light_command(args, console_say);
}

/* The compass without its app, and its heading. */
static void cmd_compass(const char *args)
{
	if (!hub_has_compass()) {
		console_say("compass: none on this watch\n");
		return;
	}
	if (!strncmp(args, "on", 2) || !strncmp(args, "off", 3))
		hub_compass_set_enabled(args[1] == 'n');
	float deg = 0;
	int acc = hub_heading(&deg);
	console_say("compass: heading %d, accuracy %d\n", acc < 0 ? -1 : (int)deg, acc);
	hub_status(console_say);
}

static void cmd_hands(const char *args)
{
	uint32_t minute, hour, steps = 1, opts = 0;
	if (!strncmp(args, "cal ", 4)) {
		args += 4;
		bool hr = *args == 'h';
		while (*args && *args != ' ')
			args++;
		while (*args == ' ')
			args++;
		bool ccw = !strncmp(args, "ccw", 3);
		if (!ccw && strncmp(args, "cw", 2)) {
			console_say("usage: hands cal minute|hour cw|ccw [steps]\n");
			return;
		}
		args += ccw ? 3 : 2;
		if (*args && (!console_parse_num(&args, 10, &steps) || steps < 1 || steps > 179)) {
			console_say("hands: 1 to 179 steps\n");
			return;
		}
		hands_calibrate(hr, ccw, (uint8_t)steps);
	} else if (!strncmp(args, "one ", 4)) {
		args += 4;
		bool hr = *args == 'h';
		while (*args && *args != ' ')
			args++;
		if (!console_parse_num(&args, 10, &minute) || minute > 179 ||
		    (*console_skip_spaces(args) && !console_parse_num(&args, 0, &opts)) ||
		    opts > 0xff) {
			console_say("usage: hands one minute|hour <pos> [opts]\n");
			return;
		}
		hands_move_one(hr, (uint8_t)minute, (uint8_t)opts);
	} else if (!strncmp(args, "aside", 5))
		hands_aside(true);
	else if (!strncmp(args, "time", 4))
		hands_aside(false);
	else if (*args) {
		if (!console_parse_num(&args, 10, &minute) ||
		    !console_parse_num(&args, 10, &hour) || minute > 179 || hour > 179 ||
		    (*console_skip_spaces(args) && !console_parse_num(&args, 0, &opts)) ||
		    opts > 0xff) {
			console_say(
				"usage: hands [aside | time | <minute> <hour> [opts] | one minute|hour <pos> [opts] | "
				"cal minute|hour cw|ccw [steps]]\n");
			return;
		}
		hands_move((uint8_t)minute, (uint8_t)hour, (uint8_t)opts);
	}
	hands_status(console_say);
}

const struct console_command display_commands[] = {
	{ "bright", "<0-255>", cmd_bright },
	{ "dcs", "<cmd> [<byte>...] | lp on|off | keep on|off", cmd_dcs },
	{ "backlight", "[peek | auto | <brightness> <pixel> white|red | lux [off]]",
	  cmd_backlight },
	{ "hands",
	  "[aside | time | <minute 0-179> <hour 0-179> [opts] | one minute|hour <pos> [opts] | cal minute|hour cw|ccw [steps]]",
	  cmd_hands },
	{ "compass", "[on | off]", cmd_compass },
	{ "light", "[sweep [black|white|crop|grid [columns rows [x y w h]]] | screen <percent>]",
	  cmd_light },
	{ 0 },
};
