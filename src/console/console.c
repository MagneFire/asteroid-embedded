/* Line-oriented command console. An attached terminal feeds it raw bytes
 * that are edited into a line and run on return; with echo on, the
 * terminal is taken to be in raw mode, so output newlines become CRLF and
 * a prompt is shown. console_exec runs a single line for a caller with
 * its own output. A sink can say how much it takes without waiting; a
 * command with more to say than that continues on later passes of the
 * main loop, and the prompt or the caller's done comes when it ends. */
#include <string.h>
#include "asteroid.h"
#include "frame.h"
#include "display/display.h"
#include "bt/bt.h"
#include "storage/storage.h"
#include "prof.h"
#include "gpu/sgx.h"
#include "gpu/sgx_draw.h"
#include "gpu/sgx_compose.h"
#include "gpu/paint.h"
#include "sensors/hub.h"
#include "actions.h"
#include "input/touch.h"
#include "screenshot/screenshot.h"
#include "notify/notify.h"
#include "media/media.h"
#include "agenda.h"
#include "audio/speaker.h"
#include "ui/ui.h"
#include "ui/rotation.h"
#include "power.h"
#include "console.h"
#include "usb/adb.h"
#ifdef SOC_AP_LINK
#include "companion/companion.h"
#endif
#ifdef SOC_MCU_SWD
#include "sensors/mcu_swd.h"
#endif

#define LINE_LEN 128
#define PROMPT   "> "

typedef void (*out_fn)(const char *s, size_t n, void *ctx);
typedef size_t (*room_fn)(void *ctx);

static char line[LINE_LEN];
static size_t line_len;
static bool last_cr;
static out_fn term_out;
static room_fn term_room;
static void *term_ctx;
static bool term_echo;

static out_fn cur_out;
static room_fn cur_room;
static void *cur_ctx;
/* The rest of a command, run on each pass until it returns false. */
static bool (*more)(void);
static bool hurry, cur_crlf;
/* Terminal input for the running command as it is typed, and ctrl-C
 * (or ctrl-] from such input) since it started. */
static void (*pass)(const char *buf, size_t n);
static bool cancelled;

/* Lines arrive from the USB stack (CDC and adb callbacks), which also
 * runs under the display's idle hook, so a command is not run where its
 * line arrives: it waits in this slot until console_poll runs it from the
 * main loop. A terminal line uses the terminal sink of that moment, so a
 * shell that closes in between gets nothing; an exec job keeps its own
 * sink and tells its owner when it is done. */
static struct {
	bool pending, terminal;
	char line[LINE_LEN];
	out_fn out;
	room_fn room;
	void *ctx;
	void (*done)(void *ctx);
} job;

static bool running;

static void emit_to(out_fn out, void *ctx, bool crlf, const char *s, size_t n)
{
	if (!out)
		return;
	if (!crlf) {
		out(s, n, ctx);
		return;
	}
	while (n) {
		size_t k = 0;
		while (k < n && s[k] != '\n')
			k++;
		if (k)
			out(s, k, ctx);
		if (k == n)
			break;
		out("\r\n", 2, ctx);
		s += k + 1;
		n -= k + 1;
	}
}

/* Command output goes to the sink of the command being run. */
static void emit(const char *s, size_t n)
{
	emit_to(cur_out, cur_ctx, cur_crlf, s, n);
}

/* Echo and prompts go to the terminal, whatever is running: input can
 * arrive while a command runs from the main loop. */
static void term_emit(const char *s, size_t n)
{
	emit_to(term_out, term_ctx, term_echo, s, n);
}

void console_say(const char *fmt, ...)
{
	char buf[192];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof buf - 1)
		n = (int)sizeof buf - 1;
	if (n > 0)
		emit(buf, (size_t)n);
}

const char *console_skip_spaces(const char *p)
{
	while (*p == ' ' || *p == '\t')
		p++;
	return p;
}

bool console_parse_num(const char **p, int base, uint32_t *v)
{
	const char *s = console_skip_spaces(*p);
	char *end;
	if (!*s)
		return false;
	*v = (uint32_t)strtoul(s, &end, base);
	if (end == s || (*end && *end != ' ' && *end != '\t'))
		return false;
	*p = end;
	return true;
}

/* How much the sink takes now: at most a few KiB per pass, half of it
 * where newlines turn into CRLF. */
static size_t sink_room(void)
{
	size_t r = cur_room ? cur_room(cur_ctx) : SIZE_MAX;
	if (r > 4096)
		r = 4096;
	return cur_crlf ? r / 2 : r;
}

static void cmd_help(const char *args);

#ifdef SOC_BURST
static void cmd_burst(const char *args)
{
	burst_command(args, console_say);
}

static void cmd_cache(const char *args)
{
	cache_command(args, console_say);
}
#endif

#ifdef SOC_FAULT_KEPT
static void cmd_fault(const char *args)
{
	fault_command(console_skip_spaces(args), console_say);
}
#endif

#ifdef SOC_PMU_OTG
static void cmd_usb(const char *args)
{
	bcmpmu_otg_command(args, console_say);
}
#endif

#ifdef SOC_MODEM
static void cmd_modem(const char *args)
{
	modem_command(args, console_say);
}
#endif

#ifdef SOC_MCU_SWD
static void cmd_mcu(const char *args)
{
	mcu_command(args, console_say);
}
#endif

#ifdef SOC_AP_LINK
static void cmd_link(const char *args)
{
	if (!*args)
		companion_status(console_say);
	else if (!companion_set_mode(args))
		console_say("usage: link [normal | wristband]\n");
}
#endif

#ifdef SOC_SIM
static void cmd_sim(const char *args)
{
	sim_command(args, console_say);
}
#endif

static void cmd_echo(const char *args)
{
	console_say("%s\n", args);
}

#ifdef SGX_BASE
extern const struct console_command sgx_commands[];
#endif

#ifdef SOC_PMU_OTG
static const struct console_command usb_commands[] = {
	{ "usb", "otg [auto|on]", cmd_usb },
	{ 0 },
};
#endif

#ifdef SOC_MODEM
static const struct console_command modem_commands[] = {
	{ "modem", "[park | cp norf | cplog on|off | crash [addr] | status]", cmd_modem },
	{ 0 },
};
#endif

#ifdef SOC_AP_LINK
static const struct console_command link_commands[] = {
	{ "link", "[normal | wristband]", cmd_link },
	{ 0 },
};
#endif

#ifdef SOC_MCU_SWD
static const struct console_command mcu_commands[] = {
	{ "mcu", MCU_USAGE, cmd_mcu },
	{ 0 },
};
#endif

#ifdef SOC_BURST
static const struct console_command burst_commands[] = {
	{ "burst", "[on|off]", cmd_burst },
	{ "cache", "[wait 1-3]", cmd_cache },
	{ 0 },
};
#endif

#ifdef SOC_FAULT_KEPT
static const struct console_command fault_commands[] = {
	{ "fault", "[test | hang]", cmd_fault },
	{ 0 },
};
#endif

#ifdef SOC_SIM
static const struct console_command sim_commands[] = {
	{ "sim", SIM_USAGE, cmd_sim },
	{ 0 },
};
#endif

const struct console_command *const soc_commands[] = {
#ifdef SGX_BASE
	sgx_commands,
#endif
#ifdef SOC_PMU_OTG
	usb_commands,
#endif
#ifdef SOC_MODEM
	modem_commands,
#endif
#ifdef SOC_AP_LINK
	link_commands,
#endif
#ifdef SOC_MCU_SWD
	mcu_commands,
#endif
#ifdef SOC_BURST
	burst_commands,
#endif
#ifdef SOC_FAULT_KEPT
	fault_commands,
#endif
#ifdef SOC_SIM
	sim_commands,
#endif
	NULL,
};

extern const struct console_command system_commands[], display_commands[], power_commands[],
	hw_commands[], bt_commands[], storage_commands[], hub_commands[], app_commands[];

static const struct console_command first_commands[] = {
	{ "help", "", cmd_help },
	{ 0 },
};

static const struct console_command last_commands[] = {
	{ "echo", "<text>", cmd_echo },
	{ 0 },
};

/* In the order help lists them: the SoC's own commands after the common ones. */
static const struct console_command *const common_groups[] = {
	first_commands, system_commands,  display_commands, power_commands, hw_commands,
	bt_commands,    storage_commands, hub_commands,     app_commands,   NULL,
};
static const struct console_command *const last_groups[] = { last_commands, NULL };

static const struct console_command *
find(bool (*match)(const struct console_command *c, const char *arg), const char *arg)
{
	const struct console_command *const *const lists[] = { common_groups, soc_commands,
							       last_groups };
	for (unsigned l = 0; l < ARRAY_SIZE(lists); l++)
		for (const struct console_command *const *g = lists[l]; *g; g++)
			for (const struct console_command *c = *g; c->name; c++)
				if (match(c, arg))
					return c;
	return NULL;
}

static bool list(const struct console_command *c, const char *arg)
{
	console_say("%s %s\n", c->name, c->usage);
	return false;
}

static bool named(const struct console_command *c, const char *name)
{
	return !strcmp(name, c->name);
}

static void cmd_help(const char *args)
{
	find(list, NULL);
}

static void run(const char *text)
{
	frame_busy(time_ms());
	char buf[LINE_LEN];
	size_t n = 0;
	text = console_skip_spaces(text);
	while (n < sizeof buf - 1 && text[n])
		n++;
	memcpy(buf, text, n);
	while (n && (buf[n - 1] == ' ' || buf[n - 1] == '\t' || buf[n - 1] == '\r' ||
		     buf[n - 1] == '\n'))
		n--;
	buf[n] = 0;
	if (!n)
		return;
	char *args = buf;
	while (*args && *args != ' ' && *args != '\t')
		args++;
	if (*args)
		*args++ = 0;
	args = (char *)console_skip_spaces(args);
	const struct console_command *c = find(named, buf);
	if (!c) {
		console_say("unknown command: %s\n", buf);
		return;
	}
	/* Some commands take seconds on the sleep clock. */
	bool slow = cpu_clock_is_slow();
	if (slow)
		cpu_clock_slow(false);
	c->fn(args);
	if (slow)
		cpu_clock_slow(true);
}

void console_continue(bool (*fn)(void))
{
	more = fn;
}

void console_hurry(void)
{
	hurry = true;
}

bool console_hurried(void)
{
	return running && more && hurry;
}

void console_passthrough(void (*fn)(const char *buf, size_t n))
{
	pass = fn;
}

bool console_cancelled(void)
{
	return cancelled;
}

bool console_connected(void)
{
	return cur_out != NULL;
}

size_t console_room(void)
{
	return cur_out ? sink_room() : 0;
}

void console_write(const char *s, size_t n)
{
	emit(s, n);
}

static void use_terminal(void)
{
	cur_out = term_out;
	cur_room = term_room;
	cur_ctx = term_ctx;
	cur_crlf = term_echo;
}

static void prompt(void)
{
	if (term_echo)
		term_emit(PROMPT, sizeof PROMPT - 1);
}

void console_init(void)
{
	line_len = 0;
	last_cr = false;
	term_out = NULL;
	cur_out = NULL;
	job.pending = running = false;
	more = NULL;
	pass = NULL;
}

static bool busy(void)
{
	return job.pending || running;
}

/* A command is queued or running. */
bool console_busy(void)
{
	return busy();
}

static void queue(const char *text)
{
	size_t n = strlen(text);
	if (n > LINE_LEN - 1)
		n = LINE_LEN - 1;
	memcpy(job.line, text, n);
	job.line[n] = 0;
	job.pending = true;
}

void console_input(const char *buf, size_t n)
{
	if (pass && running && job.terminal) {
		size_t k = 0;
		while (k < n && buf[k] != 0x1d)
			k++;
		if (k)
			pass(buf, k);
		if (k < n)
			cancelled = true;
		return;
	}
	for (size_t i = 0; i < n; i++) {
		char c = buf[i];
		if (c == '\r' || c == '\n') {
			bool skip = c == '\n' && last_cr;
			last_cr = c == '\r';
			if (skip)
				continue;
			if (term_echo)
				term_emit("\n", 1);
			line[line_len] = 0;
			line_len = 0;
			if (busy()) {
				term_emit("busy\n", 5);
				prompt();
			} else {
				job.terminal = true;
				queue(line);
			}
			continue;
		}
		last_cr = false;
		if (c == 0x7f || c == 0x08) {
			if (line_len) {
				while (--line_len && (line[line_len] & 0xc0) == 0x80)
					;
				if (term_echo)
					term_emit("\b \b", 3);
			}
		} else if (c == 0x03) {
			line_len = 0;
			if (term_echo)
				term_emit("^C\n", 3);
			if (running && job.terminal)
				cancelled = true;
			else
				prompt();
		} else if ((unsigned char)c >= 0x20 && c != 0x7f && line_len < LINE_LEN - 1) {
			line[line_len++] = c;
			if (term_echo)
				term_emit(&c, 1);
		}
	}
}

bool console_exec(const char *text, out_fn out, room_fn room, void *ctx, void (*done)(void *ctx))
{
	if (busy())
		return false;
	job.terminal = false;
	job.out = out;
	job.room = room;
	job.ctx = ctx;
	job.done = done;
	queue(text);
	return true;
}

void console_cancel(void *ctx)
{
	if (job.terminal || job.ctx != ctx)
		return;
	if (running) {
		cur_out = NULL;
		cur_room = NULL;
		cur_ctx = NULL;
		job.done = NULL;
	} else {
		job.pending = false;
	}
}

static void finish(void)
{
	bool term = job.terminal;
	void (*done)(void *) = job.done;
	void *ctx = job.ctx;
	more = NULL;
	pass = NULL;
	running = false;
	use_terminal();
	if (term)
		prompt();
	else if (done)
		done(ctx);
}

void console_poll(void)
{
	hurry = false;
	if (running) {
		if (more && more())
			return;
		finish();
		return;
	}
	if (!job.pending)
		return;
	job.pending = false;
	running = true;
	cancelled = false;
	if (job.terminal) {
		use_terminal();
	} else {
		cur_out = job.out;
		cur_room = job.room;
		cur_ctx = job.ctx;
		cur_crlf = false;
	}
	run(job.line);
	if (more && more())
		return;
	finish();
}

void console_attach(out_fn out, room_fn room, void *ctx, bool echo)
{
	term_out = out;
	term_room = room;
	term_ctx = ctx;
	term_echo = echo;
	line_len = 0;
	last_cr = false;
	if (job.terminal)
		job.pending = false;
	if (!running)
		use_terminal();
	prompt();
}

void console_detach(void)
{
	term_out = NULL;
	term_room = NULL;
	term_ctx = NULL;
	term_echo = false;
	line_len = 0;
	if (job.terminal)
		job.pending = false;
	if (!running || job.terminal)
		use_terminal();
}
