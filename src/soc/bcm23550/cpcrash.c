/* The summary a crashed CP leaves in its own RAM, laid out as the
 * vendor's dump.h has it. Every pointer in it is physical, and only
 * those into the modem's RAM or the IPC window are followed. */
#include "asteroid.h"

#ifndef CP_MEM
#define CP_MEM(pa) ((const volatile uint8_t *)(uintptr_t)(pa))
#endif

#define CP_MEM_END (IPC_BASE + IPC_SIZE)
#define STR_MAX    60u
#define REG_WORDS  20u

enum {
	CS_REASON,
	CS_FILE,
	CS_LINE,
	CS_VALUE,
	CS_PTR,
	CS_SIZE,
	CS_LINK_SIGNATURE,
	CS_DSP_VERSION,
	CS_FW_VERSION,
	CS_PROJECT_VERSION,
	CS_DECODER_VERSION,
	CS_THREAD,
	CS_TIME,
	CS_SAVE_REG_AREA,
	CS_FUNC_TRACE,
	CS_MEM_DUMP,
	CS_WORDS
};

static bool in_cp(uint32_t pa, uint32_t len)
{
	return pa >= CP_RAM_BASE && pa < CP_MEM_END && len <= CP_MEM_END - pa;
}

static uint32_t cp_word(uint32_t pa)
{
	return *(const volatile uint32_t *)CP_MEM(pa);
}

static void cp_string(char out[STR_MAX + 3], uint32_t pa)
{
	if (!in_cp(pa, 1)) {
		snprintf(out, STR_MAX + 3, "%08lx", pa);
		return;
	}
	const volatile uint8_t *s = CP_MEM(pa);
	char *o = out;
	*o++ = '"';
	for (uint32_t i = 0; i < STR_MAX && in_cp(pa + i, 1) && s[i]; i++)
		*o++ = s[i] >= 0x20 && s[i] < 0x7f ? (char)s[i] : '.';
	*o++ = '"';
	*o = 0;
}

static void cp_regs(uint32_t pa, say_fn say)
{
	if (pa & 3 || !in_cp(pa, REG_WORDS * 4)) {
		say("modem: crash regs %08lx not in CP RAM\n", pa);
		return;
	}
	for (uint32_t i = 0; i < REG_WORDS; i += 10) {
		char line[100], *o = line;
		for (uint32_t k = i; k < i + 10; k++)
			o += snprintf(o, line + sizeof line - o, " %08lx", cp_word(pa + 4 * k));
		say("modem: crash regs %08lx:%s\n", pa + 4 * i, line);
	}
}

void cp_crash_print(uint32_t at, say_fn say)
{
	if (at & 3 || !in_cp(at, CS_WORDS * 4)) {
		say("modem: crash summary %08lx not in CP RAM\n", at);
		return;
	}
	uint32_t w[CS_WORDS];
	for (uint32_t i = 0; i < CS_WORDS; i++)
		w[i] = cp_word(at + 4 * i);
	char reason[STR_MAX + 3], file[STR_MAX + 3], thread[STR_MAX + 3];
	cp_string(reason, w[CS_REASON]);
	cp_string(file, w[CS_FILE]);
	cp_string(thread, w[CS_THREAD]);
	say("modem: crash summary %08lx: reason %s, file %s, line %lu\n", at, reason, file,
	    w[CS_LINE]);
	say("modem: crash value %lu/0x%lx, thread %s, time %lu\n", w[CS_VALUE], w[CS_VALUE], thread,
	    w[CS_TIME]);
	cp_regs(w[CS_SAVE_REG_AREA], say);
}
