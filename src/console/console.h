#ifndef CONSOLE_H
#define CONSOLE_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

void console_init(void);
void console_input(const char *buf, size_t len);
bool console_exec(const char *line, void (*out)(const char *text, size_t len, void *ctx),
		  size_t (*room)(void *ctx), void *ctx, void (*done)(void *ctx));
void console_cancel(void *ctx);
void console_attach(void (*out)(const char *text, size_t len, void *ctx), size_t (*room)(void *ctx),
		    void *ctx, bool echo);
/* Does nothing once another terminal has attached. */
void console_detach(void (*out)(const char *text, size_t len, void *ctx), void *ctx);
bool console_is_busy(void);
void console_poll(void);

struct console_command {
	const char *name, *usage;
	void (*fn)(const char *args);
};

extern const struct console_command system_commands[], display_commands[], power_commands[],
	hw_commands[], bt_commands[], storage_commands[], hub_commands[], app_commands[],
	sgx_commands[];
extern const struct console_command *const soc_commands[];

/* A command's output, and the parsing the commands share. */
void console_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* The usage of the command being run, as help lists it. */
void console_say_usage(void);
const char *console_skip_spaces(const char *text);
bool console_parse_num(const char **pos, int base, uint32_t *value);
/* Whether the text starts with the word, ended by a space or the end of
 * the text. Moves on to what follows it. */
bool console_parse_word(const char **pos, const char *word);

/* For the command being run: fn runs on each later pass of the main
 * loop until it returns false; the prompt or done comes after that. */
void console_continue(bool (*fn)(void));
/* From the command or fn: it has more to do at once, so the main loop
 * goes round again instead of sleeping until its next tick. */
void console_hurry(void);
bool console_is_hurried(void);
/* What the terminal types goes to fn as it arrives instead of to the
 * line editor, until the command ends or ctrl-] cancels it. fn runs
 * where input arrives, in the USB stack: it may only store it. */
void console_passthrough(void (*fn)(const char *buf, size_t len));
/* ctrl-C or ctrl-] since the command started. */
bool console_is_cancelled(void);
/* The command's output still goes somewhere: its shell or caller is
 * still there. */
bool console_is_connected(void);
/* What the output takes now without waiting. */
size_t console_get_room(void);
void console_write(const char *text, size_t len);
#endif
