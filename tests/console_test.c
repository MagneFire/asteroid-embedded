/* Console commands and line editing on the host. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "console/console.h"
#include "stubs.h"

static char out[8192];
static size_t out_len;

static void collect(const char *s, size_t n, void *ctx)
{
	if (out_len + n < sizeof out) {
		memcpy(out + out_len, s, n);
		out_len += n;
		out[out_len] = 0;
	}
}

static void *done_ctx;
static size_t room_left = 5;

static size_t small_room(void *ctx)
{
	return room_left;
}

static void exec_done(void *ctx)
{
	done_ctx = ctx;
}

static const char *run(const char *line)
{
	out_len = 0;
	out[0] = 0;
	console_exec(line, collect, NULL, NULL, NULL);
	console_poll();
	return out;
}

int main(void)
{
	console_init();

	run("help");
	CHECK(strstr(out, "status \n"));
	CHECK(strstr(out, "mem <hex addr> [words | = <hex word>]\n"));
	CHECK(!strcmp(run("echo hello  world"), "hello  world\n"));
	CHECK(!strcmp(run("  echo   padded  "), "padded\n"));
	CHECK(!strcmp(run(""), ""));
	CHECK(!strcmp(run("frobnicate now"), "unknown command: frobnicate\n"));

	CHECK(!strcmp(run("cinema"), "cinema off\n"));
	CHECK(!strcmp(run("cinema on"), "cinema on\n"));
	CHECK(!strcmp(run("cinema bogus"), "usage: cinema [on|off]\ncinema on\n"));
	CHECK(!strcmp(run("cinema off"), "cinema off\n"));

	run("bt status");
	run("bt bogus");
	CHECK(!stub_restart_cancels);
	CHECK(!strcmp(run("bt off"), "bt off\n") && stub_restart_cancels == 1);
	run("bt");
	CHECK(stub_restart_cancels == 2);

	CHECK(!strcmp(run("offwrist deep"), "off-wrist: forced 2 idle 0 deep 0\n"));
	CHECK(!strcmp(run("offwrist force auto"), "off-wrist: forced -1 idle 0 deep 0\n"));
	CHECK(!strcmp(run("offwrist timeout 60"),
		      "off-wrist: forced -1 idle 60000 deep 14400000\n"));
	CHECK(!strcmp(run("offwrist timeout 30 90"),
		      "off-wrist: forced -1 idle 30000 deep 90000\n"));
	CHECK(strstr(run("offwrist bogus"), "usage: offwrist"));
	CHECK(strstr(run("offwrist timeout x"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout 0"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout 600 60"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout 4294968"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout 99999999999"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout 60 99999999999"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout -5"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout 30 90 5"), "usage: offwrist timeout"));
	CHECK(strstr(run("offwrist timeout 30 90x"), "usage: offwrist timeout"));
	/* None of those changed it. */
	CHECK(!strcmp(run("offwrist"), "off-wrist: forced -1 idle 30000 deep 90000\n"));
	CHECK(!strcmp(run("offwrist timeout 60 60"),
		      "off-wrist: forced -1 idle 60000 deep 60000\n"));
	CHECK(!strcmp(run("offwrist timeout 20000"),
		      "off-wrist: forced -1 idle 20000000 deep 20000000\n"));

	CHECK(!strcmp(run("nightstand timeout 2"), "nightstand: display off after 2 s\n"));
	CHECK(strstr(run("nightstand"), "usage: nightstand timeout"));
	CHECK(strstr(run("nightstand timeout"), "usage: nightstand timeout"));
	CHECK(strstr(run("nightstand timeout 0"), "usage: nightstand timeout"));
	CHECK(strstr(run("nightstand timeout 2 3"), "usage: nightstand timeout"));

	CHECK(!strcmp(run("notify"), "test 1\n"));
	CHECK(strstr(stub_notify, "<id>-1</id>") &&
	      strstr(stub_notify, "<bo>Test notification 1</bo>"));
	CHECK(!strcmp(run("notify Fish & <chips>"), "test 2\n"));
	CHECK(strstr(stub_notify, "<bo>Fish &amp; &lt;chips&gt;</bo><vb>normal</vb></insert>"));
	CHECK(!strcmp(run("notify remove 2"), "removed test 2\n"));
	CHECK(!strcmp(stub_notify, "<removed><id>-2</id></removed>"));
	CHECK(!strcmp(run("notify remove"), "usage: notify remove <n>\n"));
	CHECK(!strcmp(run("notify removed 2"), "test 3\n"));

	CHECK(!strcmp(run("hands cal hour ccw 3"), ""));
	CHECK(strstr(run("hands cal hours cw"), "usage: hands cal"));
	CHECK(strstr(run("hands cal minute cwx"), "usage: hands cal"));
	CHECK(strstr(run("hands timer"), "usage: hands [aside"));

	CHECK(!strcmp(run("agenda"), "no events\n"));
	CHECK(!strcmp(run("agenda add 2026-11-12 09:30 10:15 Dentist at noon"), "added 1\n"));
	CHECK(!strcmp(run("agenda add 2026-11-12 08:00 08:30"), "added 1\n"));
	CHECK(!strcmp(
		run("agenda"),
		"1 2026-11-12 08:00-08:30 Untitled event\n2 2026-11-12 09:30-10:15 Dentist at noon\n"));
	CHECK(!strncmp(run("agenda add 2026-02-30 09:30 10:15 x"), "usage: agenda [add", 18));
	CHECK(!strncmp(run("agenda del 3"), "usage: agenda [add", 18));
	CHECK(!strcmp(run("agenda del 1"), "deleted 1\n"));
	CHECK(!strcmp(run("agenda"), "1 2026-11-12 09:30-10:15 Dentist at noon\n"));
	CHECK(!strncmp(run("agenda list"), "usage: agenda [add", 18));

	CHECK(!strncmp(run("uibench 1 1 3"), "panel 1: ", 9) && stub_repaints == 3);
	CHECK(!strncmp(run("uibench 2 0"), "panel 2: ", 9) && stub_repaints == 13);
	CHECK(!strcmp(run("uibench 9 1"), "usage: uibench <0-6> <0 cpu | 1 gpu> [times]\n"));

	CHECK(!strcmp(run("mem 1000"), "00001000: deadaeef\n"));
	CHECK(!strcmp(run("mem 0x1000 5"),
		      "00001000: deadaeef deadaeeb deadaee7 deadaee3\n00001010: deadaeff\n"));
	CHECK(!strcmp(run("mem 1003 1"), "00001000: deadaeef\n"));
	CHECK(strstr(run("mem"), "usage: mem"));

	run("status");
	CHECK(strstr(out, "uptime 12.345 s\n"));
	CHECK(strstr(out, "build hosttest\n"));
	CHECK(strstr(out, "battery 3900 mV\n"));
	CHECK(strstr(out, "charger discharging\n"));
	CHECK(strstr(out, "stack main 64 of 256 B\n"));
	CHECK(strstr(out, "ui heap 1000 of 4096 B\n"));

	CHECK(!strcmp(run("log 2"), "line two\nline three\n"));

	/* A sink that takes 5 bytes a pass gets the log over several passes,
	 * the console busy meanwhile, and done once it is all out. */
	out_len = 0;
	out[0] = 0;
	done_ctx = NULL;
	CHECK(console_exec("log 3", collect, small_room, &out_len, exec_done));
	int passes = 0;
	while (!done_ctx && passes < 100) {
		console_poll();
		passes++;
		if (!done_ctx)
			CHECK(!console_exec("echo busy", collect, NULL, NULL, NULL));
	}
	CHECK(!strcmp(out, "line one\nline two\nline three\n"));
	CHECK(passes == 6 && done_ctx == &out_len);
	done_ctx = NULL;

	/* No room holds the output back without losing any; no room for 2 s
	 * ends the command; a cancel ends it without done. */
	out_len = 0;
	out[0] = 0;
	CHECK(console_exec("log 3", collect, small_room, &out_len, exec_done));
	console_poll();
	room_left = 0;
	console_poll();
	console_poll();
	CHECK(!strcmp(out, "line ") && !done_ctx);
	room_left = 5;
	while (!done_ctx && passes++ < 200)
		console_poll();
	CHECK(!strcmp(out, "line one\nline two\nline three\n"));
	done_ctx = NULL;
	CHECK(console_exec("log 3", collect, small_room, &out_len, exec_done));
	console_poll();
	room_left = 0;
	stub_ms += 2500;
	console_poll();
	CHECK(done_ctx == &out_len);
	done_ctx = NULL;
	room_left = 5;
	CHECK(console_exec("log 3", collect, small_room, &out_len, exec_done));
	console_poll();
	console_cancel(&out_len);
	console_poll();
	CHECK(!done_ctx && console_exec("echo after", collect, NULL, NULL, NULL));
	console_poll();
	CHECK(!strcmp(run("rtc 5000"), "rtc 5000\n"));
	CHECK(stub_rtc == 5000);
	run("bright 128");
	CHECK(stub_brightness == 128);
	CHECK(strstr(run("bright 300"), "usage"));
	run("sleep");
	CHECK(stub_asleep);
	run("wake");
	CHECK(!stub_asleep);
	run("awake on");
	CHECK(stub_keep_awake && !stub_asleep);
	run("awake off");
	CHECK(!stub_keep_awake);

	out_len = 0;
	console_attach(collect, NULL, NULL, true);
	CHECK(!strcmp(out, "> "));
	out_len = 0;
	console_input("ecx\x7fho hi\r\n", 11);
	console_poll();
	CHECK(!strcmp(out, "ecx\b \bho hi\r\nhi\r\n> "));
	out_len = 0;
	console_say_usage();
	CHECK(out_len == 0);
	/* Typed-ahead input is echoed before the earlier command runs. */
	console_input("echo a\nech", 10);
	console_poll();
	console_input("o bb\b\bc\r", 9);
	console_poll();
	CHECK(!strcmp(out, "echo a\r\necha\r\n> o bb\b \b\b \bc\r\nc\r\n> "));
	/* A second line before the first ran is refused. */
	out_len = 0;
	console_input("echo one\recho two\r", 18);
	CHECK(!strcmp(out, "echo one\r\necho two\r\nbusy\r\n> "));
	out_len = 0;
	console_poll();
	CHECK(!strcmp(out, "one\r\n> "));
	console_detach(collect, NULL);
	out_len = 0;
	console_input("echo gone\r", 10);
	console_poll();
	CHECK(out_len == 0);
	/* A line typed on a shell that closes before it ran never runs. */
	console_attach(collect, NULL, NULL, true);
	console_input("echo late\r", 10);
	console_detach(collect, NULL);
	console_attach(collect, NULL, NULL, true);
	out_len = 0;
	console_poll();
	CHECK(out_len == 0);
	console_detach(collect, NULL);

	/* A terminal that another one took over from closes alone. */
	console_attach(collect, NULL, &room_left, true);
	console_attach(collect, NULL, NULL, true);
	console_detach(collect, &room_left);
	out_len = 0;
	console_input("echo kept\r", 10);
	console_poll();
	CHECK(!strcmp(out, "echo kept\r\nkept\r\n> "));
	console_detach(collect, NULL);

	/* Nor does a command of the first one write to it any more. */
	room_left = 6;
	console_attach(collect, small_room, &room_left, true);
	console_input("log 3\r", 6);
	console_poll();
	CHECK(console_is_busy() && console_is_connected());
	console_attach(collect, NULL, NULL, true);
	console_detach(collect, &room_left);
	CHECK(!console_is_connected());
	out_len = 0;
	console_poll();
	CHECK(!console_is_busy() && !strcmp(out, "> "));
	console_detach(collect, NULL);

	/* ctrl-C ends a command that is still going, with the prompt after
	 * it; with nothing running it only clears the line. */
	room_left = 6;
	console_attach(collect, small_room, &out_len, true);
	out_len = 0;
	console_input("log 3\r", 6);
	console_poll();
	CHECK(console_is_busy() && !strcmp(out, "log 3\r\nlin"));
	console_input("\x03", 1);
	CHECK(console_is_busy() && !strcmp(out, "log 3\r\nlin^C\r\n"));
	console_poll();
	CHECK(!console_is_busy() && !strcmp(out, "log 3\r\nlin^C\r\n> "));
	out_len = 0;
	console_input("ech\x03", 4);
	CHECK(!strcmp(out, "ech^C\r\n> "));
	console_detach(collect, &out_len);
	room_left = 5;

	/* A passthrough command gets what is typed, up to ctrl-]. */
	console_attach(collect, NULL, NULL, true);
	console_input("mcu shell\r", 10);
	console_poll();
	console_input("ls\r", 3);
	console_poll();
	CHECK(console_is_busy() && !strcmp(stub_mcu_in, "ls\r"));
	console_input("x\x1dy", 3);
	console_poll();
	CHECK(!console_is_busy() && !strcmp(stub_mcu_in, "ls\rx"));
	out_len = 0;
	console_input("echo back\r", 10);
	console_poll();
	CHECK(!strcmp(out, "echo back\r\nback\r\n> "));
	console_detach(collect, NULL);

	console_attach(collect, NULL, NULL, false);
	out_len = 0;
	console_input("echo raw\n", 9);
	console_poll();
	CHECK(!strcmp(out, "raw\n"));
	/* UTF-8 is kept, and a backspace takes the whole character. */
	out_len = 0;
	console_input("echo zó中\x7f\x7f\xc5\x82\n", 16);
	console_poll();
	CHECK(!strcmp(out, "z\xc5\x82\n"));
	console_detach(collect, NULL);

	/* An exec job waits for console_poll, is refused while one is
	 * pending, and can be cancelled before or muted while it runs. */
	out_len = 0;
	CHECK(console_exec("echo first", collect, NULL, &out_len, exec_done));
	CHECK(!console_exec("echo second", collect, NULL, &out_len, exec_done));
	CHECK(out_len == 0 && !done_ctx);
	console_poll();
	CHECK(!strcmp(out, "first\n") && done_ctx == &out_len);
	done_ctx = NULL;
	out_len = 0;
	CHECK(console_exec("echo dropped", collect, NULL, &out_len, exec_done));
	console_cancel(&out_len);
	console_poll();
	CHECK(out_len == 0 && !done_ctx);
	CHECK(console_exec("echo kept", collect, NULL, &out_len, exec_done));
	console_cancel(&done_ctx);
	console_poll();
	CHECK(!strcmp(out, "kept\n") && done_ctx == &out_len);

	CHECK(strstr(run("hub steps normal"), "normal mode: set") &&
	      !strcmp(stub_hub_option, "steps_lp") && !stub_hub_option_v);
	CHECK(strstr(run("hub steps lp"), "low power mode: set") && stub_hub_option_v == 1);
	CHECK(strstr(run("hub steps threshold 80"), "80 mg: set") &&
	      !strcmp(stub_hub_option, "steps_threshold") && stub_hub_option_v == 80);
	CHECK(strstr(run("hub steps threshold 5"), "usage: hub steps") && stub_hub_option_v == 80);
	CHECK(strstr(run("hub steps fast"), "usage: hub steps"));
	CHECK(strstr(run("hub steps samples"), "by samples: set") &&
	      !strcmp(stub_hub_option, "steps_library") && !stub_hub_option_v);
	CHECK(strstr(run("hub steps hub"), "by the hub: set") && stub_hub_option_v == 1);

	const char *text = "cal  minute";
	CHECK(console_parse_word(&text, "cal") && !strcmp(text, "minute"));
	CHECK(!console_parse_word(&text, "min") && !strcmp(text, "minute"));
	CHECK(!console_parse_word(&text, "minutes") && !strcmp(text, "minute"));
	CHECK(console_parse_word(&text, "minute") && !*text);
	CHECK(!console_parse_word(&text, "cw"));

	printf("console_test: %s\n", stub_failures ? "FAILED" : "ok");
	return stub_failures != 0;
}
