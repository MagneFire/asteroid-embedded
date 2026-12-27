#include <string.h>
#include "asteroid.h"
#include "sensors/hub.h"
#include "ui/rotation.h"
#include "power.h"
#include "console.h"

static void cmd_sleep(const char *args)
{
	power_request(true);
}

static void cmd_wake(const char *args)
{
	power_request(false);
}

/* awake on|off: keeps the watch from sleeping on its own, for testing. */
static void cmd_awake(const char *args)
{
	bool on = !strcmp(args, "on");
	if (!on && strcmp(args, "off")) {
		console_say("usage: awake on|off\n");
		return;
	}
	power_keep_awake(on);
	if (on)
		power_request(false);
	console_say("awake %s\n", on ? "held" : "released");
}

static void cmd_ticks(const char *args)
{
	bool on = !strcmp(args, "on");
	if (!on && strcmp(args, "off")) {
		console_say("usage: ticks on|off\n");
		return;
	}
	haptics_set_ticks(on);
	console_say("crown ticks %s\n", on ? "on" : "off");
}

/* idle wfi|core|gdhs|cluster: the deepest idle state, for comparing them;
 * gdhs keeps the cluster from going through the RPM. With no level, the
 * SoC's idle status where it has one. */
static void cmd_idle(const char *args)
{
	static const char *const names[] = { "wfi", "core", "gdhs", "cluster" };
#ifdef SOC_IDLE_STATUS
	if (!*args) {
		cpu_idle_status(console_say);
		return;
	}
#endif
	for (unsigned i = 0; i < ARRAY_SIZE(names); i++)
		if (!strcmp(args, names[i])) {
			cpu_idle_limit((enum idle_level)i);
			console_say("idle down to %s\n", names[i]);
			return;
		}
	console_say("usage: idle wfi|core|gdhs|cluster\n");
}

/* rotate [0|90|180|270|auto]: turns the screen as in nightstand mode,
 * held at that angle until auto, for testing. */
static void cmd_rotate(const char *args)
{
	if (*args) {
		uint32_t a;
		bool any = !strcmp(args, "auto");
		if (!any && (!console_parse_num(&args, 10, &a) || a % 90 || a >= 360)) {
			console_say("usage: rotate [0|90|180|270|auto]\n");
			return;
		}
		rotation_hold(any ? -1 : (int)a, time_ms());
	}
	console_say("rotation %d\n", rotation_angle());
}

static void cmd_set(const char *args)
{
	bool found = false;
	for (unsigned i = 0; i < SETTINGS; i++) {
		const char *name = setting_name((enum setting)i);
		size_t n = strlen(name);
		uint32_t v;
		if (*args && (strncmp(args, name, n) || (args[n] && args[n] != ' ')))
			continue;
		const char *p = args + n;
		if (*args && *p) {
			if (!console_parse_num(&p, 10, &v) || v > 255) {
				console_say("usage: set [name [value]]\n");
				return;
			}
			setting_set((enum setting)i, (int)v);
			settings_flush();
			settings_changed();
		}
		console_say("%s %d\n", name, setting_get((enum setting)i));
		found = true;
	}
	if (!found)
		console_say("set: no setting %s\n", args);
}

static void cmd_aod(const char *args)
{
	if (!strcmp(args, "on") || !strcmp(args, "off")) {
		setting_set(SETTING_AOD, !strcmp(args, "on"));
		settings_flush();
		settings_changed();
	} else if (!strcmp(args, "draw")) {
		power_ambient_redraw();
	} else if (*args)
		console_say("usage: aod [on|off|draw]\n");
	console_say("aod %s\n", setting_get(SETTING_AOD) ? "on" : "off");
}

static void cmd_cinema(const char *args)
{
	if (!strcmp(args, "on") || !strcmp(args, "off"))
		power_set_cinema(!strcmp(args, "on"));
	else if (*args)
		console_say("usage: cinema [on|off]\n");
	console_say("cinema %s\n", power_is_cinema_on() ? "on" : "off");
}

/* Whole seconds, in ms, up to what the off-wrist still time can count. */
static bool parse_secs(const char **p, uint32_t *ms)
{
	const char *s = console_skip_spaces(*p);
	uint32_t v = 0;
	if (*s < '0' || *s > '9')
		return false;
	for (; *s >= '0' && *s <= '9'; s++) {
		v = v * 10 + (uint32_t)(*s - '0');
		if (v > INT32_MAX / 1000)
			return false;
	}
	if (*s && *s != ' ' && *s != '\t')
		return false;
	*ms = v * 1000;
	*p = s;
	return true;
}

/* offwrist [auto | active | idle | deep | force <state> | timeout <idle s> [deep s]]:
 * the off-wrist state, forced to one, or its stillness timeouts. */
static void cmd_offwrist(const char *args)
{
	static const char *const states[] = { "auto", "active", "idle", "deep" };
	if (!strncmp(args, "force ", 6))
		args = console_skip_spaces(args + 6);
	if (!strncmp(args, "timeout", 7) && (!args[7] || args[7] == ' ')) {
		const char *p = args + 7;
		uint32_t idle, deep;
		bool ok = parse_secs(&p, &idle) && idle >= 1000;
		/* Without a deep time it stays at its default, or the idle time if later. */
		if (ok && !*console_skip_spaces(p))
			deep = idle > OFF_WRIST_DEEP_MS ? idle : OFF_WRIST_DEEP_MS;
		else
			ok = ok && parse_secs(&p, &deep) && deep >= idle &&
			     !*console_skip_spaces(p);
		if (!ok) {
			console_say(
				"usage: offwrist timeout <idle s, 1 or more> [deep s, idle s or more]\n");
			return;
		}
		power_off_wrist_timeouts(idle, deep);
	} else if (*args) {
		size_t i;
		for (i = 0; i < 4 && strcmp(args, states[i]); i++)
			;
		if (i == 4) {
			console_say(
				"usage: offwrist [auto|active|idle|deep | force <state> | timeout <idle s> [deep s]]\n");
			return;
		}
		power_off_wrist_force(OFF_WRIST_AUTO + (int)i);
	}
	power_off_wrist_status(console_say);
}

/* nightstand timeout <s>: how long an OLED panel shows the always-on face
 * on the charger, for testing. */
static void cmd_nightstand(const char *args)
{
	const char *rest = args + 7;
	uint32_t limit_ms;
	if (strncmp(args, "timeout", 7) || *rest != ' ' || !parse_secs(&rest, &limit_ms) ||
	    !limit_ms || *console_skip_spaces(rest)) {
		console_say("usage: nightstand timeout <s, 1 or more>\n");
		return;
	}
	power_set_charger_aod_ms(limit_ms);
	console_say("nightstand: display off after %lu s\n", limit_ms / 1000);
}

static void cmd_rtc(const char *args)
{
	uint32_t v;
	if (*args) {
		if (!console_parse_num(&args, 10, &v)) {
			console_say("usage: rtc [seconds]\n");
			return;
		}
		rtc_write(v);
		hub_set_time();
		hands_set_time();
	}
	console_say("rtc %lu\n", rtc_read());
}

const struct console_command power_commands[] = {
	{ "sleep", "", cmd_sleep },
	{ "wake", "", cmd_wake },
	{ "awake", "on|off", cmd_awake },
	{ "ticks", "on|off", cmd_ticks },
	{ "idle", "wfi|core|gdhs|cluster", cmd_idle },
	{ "rotate", "[0|90|180|270|auto]", cmd_rotate },
	{ "aod", "[on|off|draw]", cmd_aod },
	{ "cinema", "[on|off]", cmd_cinema },
	{ "offwrist", "[auto|active|idle|deep | force <state> | timeout <idle s> [deep s]]",
	  cmd_offwrist },
	{ "nightstand", "timeout <s>", cmd_nightstand },
	{ "set", "[name [value]]", cmd_set },
	{ "rtc", "[seconds]", cmd_rtc },
	{ 0 },
};
