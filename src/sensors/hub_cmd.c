#include <string.h>
#include "asteroid.h"
#include "actions.h"
#include "audio/speaker.h"
#include "sensors/hub.h"
#include "console/console.h"

/* Some hubs only answer from the main loop, a second after the start. */
#define PRESSURE_WAIT_MS 3000

static uint32_t pressure_until;

static bool pressure_more(void)
{
	int32_t p = 0;
	if (hub_pressure(&p)) {
		console_say("hub: pressure %ld.%02ld hPa\n", (long)(p / 4096),
			    (long)(p % 4096 * 100 / 4096));
		return false;
	}
	if (console_cancelled() || (int32_t)(time_ms() - pressure_until) >= 0) {
		console_say("hub: no pressure reading\n");
		return false;
	}
	return true;
}

static void cmd_hub(const char *args)
{
	uint8_t buf[36];
	unsigned n = 0;
	if (!strcmp(args, "timepiece")) {
		if (!hub_has_timepiece()) {
			console_say("hub: no timepiece on this watch\n");
			return;
		}
		action_setting_toggled(UI_TIMEPIECE);
		console_say("hub: timepiece refused, staying on\n");
		return;
	}
	if (!strcmp(args, "pressure")) {
		if (!hub_pressure_start()) {
			console_say("hub: no pressure reading\n");
			return;
		}
		pressure_until = time_ms() + PRESSURE_WAIT_MS;
		if (pressure_more())
			console_continue(pressure_more);
		return;
	}
	if (!strncmp(args, "mode ", 5)) {
		const char *p = args + 5;
		uint32_t code = 0;
		console_parse_num(&p, 10, &code);
		console_say("hub: mode %lu: %s\n", code,
			    hub_mode(code) ? "refused (1 band, 2 ambient, 3 normal)" : "sent");
		return;
	}
	if (!strncmp(args, "turnaround ", 11)) {
		const char *p = args + 11;
		uint32_t us;
		if (!console_parse_num(&p, 10, &us) || us > 10000) {
			console_say("usage: hub turnaround <0-10000 us>\n");
			return;
		}
		console_say("hub: turnaround %lu us: %s\n", us,
			    hub_option("turnaround", us) ? "not on this watch" : "set");
		return;
	}
	if (!strncmp(args, "smd ", 4)) {
		const char *m = args + 4;
		uint32_t v = !strcmp(m, "off")   ? 0 :
			     !strcmp(m, "short") ? 2 :
			     !strcmp(m, "long")  ? 3 :
						   1;
		int ret = v == 1 ? 0 : hub_option("smd", v);
		if (v == 1)
			console_say("usage: hub smd off|short|long\n");
		else
			console_say("hub: significant motion %s: %s\n", m,
				    ret == -2 ? "not taken by the chip, trying again" :
				    ret       ? "not on this watch" :
						"set");
		return;
	}
	if (!strncmp(args, "steps ", 6)) {
		const char *p = args + 6;
		uint32_t mg = 0;
		if (!strcmp(p, "lp") || !strcmp(p, "normal")) {
			bool lp = !strcmp(p, "lp");
			console_say("hub: steps in %s mode: %s\n", lp ? "low power" : "normal",
				    hub_option("steps_lp", lp) ? "not on this watch" : "set");
			return;
		}
		if (!strcmp(p, "hub") || !strcmp(p, "samples")) {
			bool library = !strcmp(p, "hub");
			console_say("hub: steps by %s: %s\n", library ? "the hub" : "samples",
				    hub_option("steps_library", library) ? "not on this watch" :
									   "set");
			return;
		}
		if (!strncmp(p, "threshold ", 10)) {
			p += 10;
			if (console_parse_num(&p, 10, &mg) && mg >= 10 && mg <= 1000) {
				console_say("hub: steps threshold %lu mg: %s\n", mg,
					    hub_option("steps_threshold", mg) ?
						    "not on this watch" :
						    "set");
				return;
			}
		}
		if (!strncmp(p, "wm ", 3)) {
			p += 3;
			uint32_t bytes = 0;
			if (console_parse_num(&p, 10, &bytes)) {
				console_say("hub: steps watermark %lu bytes: %s\n", bytes,
					    hub_option("steps_wm", bytes) ? "not taken" : "set");
				return;
			}
		}
		console_say(
			"usage: hub steps hub|samples|lp|normal|threshold <10-1000 mg>|wm <bytes>\n");
		return;
	}
	if (!strncmp(args, "mask ", 5)) {
		bool on = !strcmp(args + 5, "on");
		if (!on && strcmp(args + 5, "off")) {
			console_say("usage: hub mask on|off\n");
			return;
		}
		console_say("hub: masking %s: %s\n", on ? "on" : "off",
			    hub_option("mask", on) ? "not on this watch" : "set");
		return;
	}
	if (strncmp(args, "send ", 5)) {
		hub_status(console_say);
		return;
	}
	args += 5;
	for (uint32_t v; n < sizeof buf && console_parse_num(&args, 16, &v) && v < 256; n++)
		buf[n] = (uint8_t)v;
	console_say("hub: send %u bytes: %d\n", n, hub_send(buf, n));
}

/* The M4 hub's registers, as the vendor's raw_i2c: bank, offset and
 * bytes in hex. */
static void cmd_m4(const char *args)
{
	uint32_t bank, offset, v;
	uint8_t w[4], r[32];
	unsigned n = 0;
	if (!strncmp(args, "pm ", 3)) {
		args += 3;
		if (!console_parse_num(&args, 10, &v) || v > 1) {
			console_say("usage: m4 pm 0|1\n");
			return;
		}
		console_say("m4: power management %s: %d\n", v ? "on" : "off",
			    hub_power_management(v));
		return;
	}
	bool rd = !strncmp(args, "rd ", 3), wr = !strncmp(args, "wr ", 3);
	if ((!rd && !wr) || (args += 3, !console_parse_num(&args, 16, &bank)) || bank > 255 ||
	    !console_parse_num(&args, 16, &offset) || offset > 255) {
		console_say(
			"usage: m4 rd <bank> <offset> <bytes> | wr <bank> <offset> <byte>... | pm 0|1 (hex)\n");
		return;
	}
	if (rd) {
		if (!console_parse_num(&args, 16, &v) || v < 1 || v > sizeof r) {
			console_say("m4: 1 to %u bytes\n", (unsigned)sizeof r);
			return;
		}
		int ret = hub_raw((uint8_t)bank, (uint8_t)offset, NULL, 0, r, v);
		console_say("m4: read %02lx %02lx: %d", bank, offset, ret);
		for (unsigned i = 0; !ret && i < v; i++)
			console_say(" %02x", r[i]);
		console_say("\n");
		return;
	}
	for (; n < sizeof w && console_parse_num(&args, 16, &v) && v < 256; n++)
		w[n] = (uint8_t)v;
	if (!n) {
		console_say("m4: 1 to %u bytes\n", (unsigned)sizeof w);
		return;
	}
	console_say("m4: write %02lx %02lx, %u bytes: %d\n", bank, offset, n,
		    hub_raw((uint8_t)bank, (uint8_t)offset, w, n, NULL, 0));
}

static void cmd_amp(const char *args)
{
	uint16_t rev;
	int ret = speaker_probe(&rev);
	if (ret)
		console_say("amp: no answer (%d)\n", ret);
	else
		console_say("amp: revision %04x\n", rev);
}

static void cmd_buzz(const char *args)
{
	static uint16_t buzz_ms;
	uint32_t n = 300;
	if (*args && !console_parse_num(&args, 10, &n)) {
		console_say("usage: buzz [ms]\n");
		return;
	}
	buzz_ms = (uint16_t)(n > 5000 ? 5000 : n);
	haptics_play(&buzz_ms, 1);
	console_say("buzz %u ms\n", buzz_ms);
}

const struct console_command hub_commands[] = {
	{ "amp", "", cmd_amp },
	{ "buzz", "[ms]", cmd_buzz },
	{ "hub",
	  "[send <hex bytes> | mode 1|2|3 | timepiece | pressure | mask on|off | turnaround <us> | steps hub|samples|lp|normal|threshold <mg>|wm <bytes> | smd off|short|long]",
	  cmd_hub },
	{ "m4", "rd <bank> <offset> <n> | wr <bank> <offset> <bytes> | pm 0|1", cmd_m4 },
	{ 0 },
};
