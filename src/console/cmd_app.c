#include <string.h>
#include "asteroid.h"
#include "input/touch.h"
#include "prof.h"
#include "frame.h"
#include "gpu/paint.h"
#include "screenshot/screenshot.h"
#include "notify/notify.h"
#include "media/media.h"
#include "agenda.h"
#include "ui/ui.h"
#include "console.h"

static void cmd_touch(const char *args)
{
	uint32_t v[5] = { 0, 0, 0, 0, 0 };
	bool swipe = !strncmp(args, "swipe ", 6), tap = !strncmp(args, "tap ", 4);
	const char *p = args + (swipe ? 6 : 4);
	unsigned need = swipe ? 4 : 2, n = 0;
	while (n < need + (swipe ? 1 : 0)) {
		while (*p == ' ')
			p++;
		if (!*p || !console_parse_num(&p, 10, &v[n]))
			break;
		n++;
	}
	if ((!swipe && !tap) || n < need) {
		console_say("usage: touch tap <x> <y> | swipe <x0> <y0> <x1> <y1> [ms]\n");
		return;
	}
	if (tap)
		touch_inject((int)v[0], (int)v[1], (int)v[0], (int)v[1], 60);
	else
		touch_inject((int)v[0], (int)v[1], (int)v[2], (int)v[3], n > 4 ? v[4] : 200);
	console_say("touch %s\n", swipe ? "swipe" : "tap");
}

static void cmd_prof(const char *args)
{
	uint32_t n;
	if (*args && console_parse_num(&args, 10, &n)) {
		prof_start(n);
		console_say("prof: taking %lu samples\n", n);
	} else
		prof_report(console_say);
}

static void cmd_frames(const char *args)
{
	uint32_t n;
	if (*args && console_parse_num(&args, 10, &n)) {
		frame_trace_start(n);
		console_say("frames: tracing %lu\n", n);
	} else
		frame_trace_report(console_say);
}

static void cmd_shot(const char *args)
{
	uint32_t n = 0;
	if (strncmp(args, "layer", 5)) {
		screenshot_to_file(-1);
	} else {
		args += 5;
		while (*args == ' ')
			args++;
		if (*args && (!console_parse_num(&args, 10, &n) || n >= UI_PANELS)) {
			console_say("usage: shot [layer [0-%u]]\n", UI_PANELS - 1);
			return;
		}
		screenshot_to_file((int)n);
	}
	console_say("encoding, then adb pull screen.jpg\n");
}

static void xml_text(char *out, size_t size, size_t *len, const char *s)
{
	for (; *s && *len + 7 < size; s++) {
		const char *e = *s == '&' ? "&amp;" :
				*s == '<' ? "&lt;" :
				*s == '>' ? "&gt;" :
					    NULL;
		if (!e) {
			out[(*len)++] = *s;
			continue;
		}
		memcpy(out + *len, e, strlen(e));
		*len += strlen(e);
	}
}

/* Plays the phone's part of the media service: the volume, whether it
 * plays, and the title and artist. */
static void cmd_media(const char *args)
{
	uint32_t vol, playing;
	if (!console_parse_num(&args, 10, &vol) || !console_parse_num(&args, 10, &playing)) {
		console_say("usage: media <volume> <playing> <title>|<artist>\n");
		return;
	}
	args = console_skip_spaces(args);
	const char *bar = strchr(args, '|');
	unsigned tn = bar ? (unsigned)(bar - args) : (unsigned)strlen(args);
	uint8_t v = (uint8_t)(vol > 100 ? 100 : vol), p = playing != 0;
	media_write(0x7001, (const uint8_t *)args, tn);
	media_write(0x7003, (const uint8_t *)(bar ? bar + 1 : ""),
		    bar ? (unsigned)strlen(bar + 1) : 0);
	media_write(0x7004, &p, 1);
	media_write(0x7006, &v, 1);
}

static void cmd_notify(const char *args)
{
	static uint32_t tests;
	char msg[600];
	size_t n;
	uint32_t i;
	if (!strncmp(args, "remove", 6)) {
		args += 6;
		if (!console_parse_num(&args, 10, &i) || !i) {
			console_say("usage: notify remove <n>\n");
			return;
		}
		n = (size_t)snprintf(msg, sizeof msg, "<removed><id>-%lu</id></removed>",
				     (unsigned long)i);
		notify_feed((const uint8_t *)msg, (unsigned)n);
		console_say("removed test %lu\n", (unsigned long)i);
		return;
	}
	i = ++tests;
	n = (size_t)snprintf(
		msg, sizeof msg,
		"<insert><id>-%lu</id><pn>console</pn><an>Console</an><ai>ios-mail</ai>"
		"<su>Test %lu</su><bo>",
		(unsigned long)i, (unsigned long)i);
	if (*args)
		xml_text(msg, sizeof msg - 32, &n, args);
	else
		n += (size_t)snprintf(msg + n, sizeof msg - n, "Test notification %lu",
				      (unsigned long)i);
	n += (size_t)snprintf(msg + n, sizeof msg - n, "</bo><vb>normal</vb></insert>");
	notify_feed((const uint8_t *)msg, (unsigned)n);
	console_say("test %lu\n", (unsigned long)i);
}

#define AGENDA_USAGE "[add <yyyy-mm-dd> <hh:mm> <hh:mm> [title] | del <n>]"

/* The agenda's events numbered from 1, or one added or deleted: the
 * watch cannot type, so this is where an event gets its title. */
static void cmd_agenda(const char *args)
{
	struct agenda_event e;
	uint32_t n;
	if (!strncmp(args, "add ", 4)) {
		if (!agenda_parse(console_skip_spaces(args + 4), &e)) {
			console_say("usage: agenda " AGENDA_USAGE "\n");
			return;
		}
		int i = agenda_set(AGENDA_EVENTS, &e);
		if (i < 0)
			console_say("agenda: full\n");
		else
			console_say("added %d\n", i + 1);
		return;
	}
	if (!strncmp(args, "del", 3)) {
		args += 3;
		if (!console_parse_num(&args, 10, &n) || !n || n > agenda_count()) {
			console_say("usage: agenda " AGENDA_USAGE "\n");
			return;
		}
		agenda_delete(n - 1);
		console_say("deleted %u\n", (unsigned)n);
		return;
	}
	if (*args) {
		console_say("usage: agenda " AGENDA_USAGE "\n");
		return;
	}
	for (unsigned i = 0; i < agenda_count(); i++) {
		const struct agenda_event *a = agenda_get(i);
		console_say("%u %04u-%02u-%02u %02u:%02u-%02u:%02u %s\n", i + 1, a->year, a->month,
			    a->day, a->start / 60, a->start % 60, a->end / 60, a->end % 60,
			    a->title);
	}
	if (!agenda_count())
		console_say("no events\n");
}

#if UI_LAYER_SIZE
static void cmd_uibench(const char *args)
{
	uint32_t p = 0, gpu = 0, n = 10;
	if (!console_parse_num(&args, 10, &p) || p >= UI_PANELS ||
	    !console_parse_num(&args, 10, &gpu) ||
	    (*console_skip_spaces(args) && !console_parse_num(&args, 10, &n)) || !n) {
		console_say("usage: uibench <0-%u> <0 cpu | 1 gpu> [times]\n", UI_PANELS - 1);
		return;
	}
	uint32_t t0 = time_us();
	for (uint32_t i = 0; i < n; i++) {
		ui_repaint(p, gpu);
		wdt_feed();
	}
	paint_wait();
	console_say("panel %lu: %lu us per repaint\n", p, (time_us() - t0) / n);
}

static void cmd_bands(const char *args)
{
	static const char *const kinds[] = { [FRAME_BANDS_SCAN] = "scan",
					     [FRAME_BANDS_PAINTED] = "painted",
					     [FRAME_BANDS_VERIFY] = "verify" };
	const char *o = console_skip_spaces(args);
	unsigned i = 0;
	while (*o && i < ARRAY_SIZE(kinds) && strcmp(o, kinds[i]))
		i++;
	if (i == ARRAY_SIZE(kinds)) {
		console_say("usage: bands [scan | painted | verify]\n");
		return;
	}
	if (*o)
		frame_bands((int)i);
	console_say("bands %s\n", kinds[frame_bands_now()]);
}
#endif

const struct console_command app_commands[] = {
	{ "touch", "tap <x> <y> | swipe <x0> <y0> <x1> <y1> [ms]", cmd_touch },
	{ "prof", "[samples]", cmd_prof },
	{ "frames", "[count]", cmd_frames },
	{ "shot", "[layer [n]]", cmd_shot },
	{ "notify", "[text] | remove <n>", cmd_notify },
	{ "agenda", AGENDA_USAGE, cmd_agenda },
	{ "media", "<volume> <playing> <title>|<artist>", cmd_media },
#if UI_LAYER_SIZE
	{ "uibench", "<panel> <gpu> [times]", cmd_uibench },
	{ "bands", "[scan | painted | verify]", cmd_bands },
#endif
	{ 0 },
};
