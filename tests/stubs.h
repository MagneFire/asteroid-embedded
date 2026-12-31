#ifndef STUBS_H
#define STUBS_H
#include <setjmp.h>
#include <stdint.h>
#include <stdbool.h>

extern uint32_t stub_ms, stub_rtc, stub_brightness;
extern bool stub_asleep, stub_keep_awake, stub_rtc_invalid;
/* The last hub option set; only steps_ ones are taken. */
extern char stub_hub_option[32];
extern uint32_t stub_hub_option_v;
extern jmp_buf *stub_reboot_jmp;
extern int stub_failures;
extern char stub_notify[1024];
extern char stub_mcu_in[64];
extern uint32_t stub_repaints;
extern unsigned stub_logs;
extern unsigned stub_restart_cancels;

#define CHECK(c)                                                                              \
	do {                                                                                  \
		if (!(c)) {                                                                   \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
			stub_failures++;                                                      \
		}                                                                             \
	} while (0)
#endif
