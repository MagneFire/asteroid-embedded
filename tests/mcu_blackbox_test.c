/* The capture of the MCU's state over a made-up link: halted before any
 * memory read, the stack kept inside SRAM and read after the log, the
 * box checked before the log is read, and the two files taken in turn. */
#include <stdio.h>
#include <string.h>
#include "lib/swd_box.h"
#include "sensors/mcu_blackbox.h"
#include "check.h"

#define DHCSR    0xe000edf0u
#define DCRSR    0xe000edf4u
#define DCRDR    0xe000edf8u
#define CFSR     0xe000ed28u
#define HFSR     0xe000ed2cu
#define LOG_BASE 0x1005b000u
#define CONSOLE  0x4000u
#define CAP      (CONSOLE - 12)

static uint8_t sram[SWD_SRAM_END - SWD_SRAM_BASE];
static uint32_t regs[21], dcrdr;
static bool halted, halt_fails;
/* Reads of memory while running, and of anything outside SRAM and the
 * system control space. */
static unsigned running_reads, stray_reads, log_reads;
/* A target that stops answering: reads from the nth on fail, 0 for
 * never; and the clock, moved on by each read. */
static unsigned reads, fail_from;
static uint32_t clock_us, read_us;

static uint32_t *word(uint32_t a)
{
	return (uint32_t *)(sram + (a - SWD_SRAM_BASE));
}

static int rd(void *ctx, uint32_t a, uint32_t *v)
{
	clock_us += read_us;
	if (fail_from && ++reads >= fail_from)
		return -1;
	if (a == DHCSR) {
		*v = (halted ? 1u << 17 : 0) | 1u << 16;
		return 0;
	}
	if (a == DCRDR) {
		*v = dcrdr;
		return 0;
	}
	if (a >= 0xe000e000u) {
		*v = a == CFSR ? 0x8200u : a == HFSR ? 0x40000000u : 0;
		return 0;
	}
	if (a < SWD_SRAM_BASE || a >= SWD_SRAM_END) {
		stray_reads++;
		return -1;
	}
	if (!halted)
		running_reads++;
	if (a >= LOG_BASE && a < LOG_BASE + CONSOLE + 2 * SWD_LOG_RECORD)
		log_reads++;
	*v = *word(a);
	return 0;
}

static int wr(void *ctx, uint32_t a, uint32_t v)
{
	if (a == DHCSR && (v & 2) && !halt_fails)
		halted = true;
	else if (a == DCRSR && v < 21)
		dcrdr = regs[v];
	return 0;
}

static void nap(void *ctx, uint32_t us)
{
	clock_us += us;
}

static uint32_t now(void *ctx)
{
	return clock_us;
}

static const struct swd_link link = { .read = rd, .write = wr, .sleep_us = nap, .now_us = now };

static void box_init(void)
{
	memset(sram, 0, sizeof sram);
	uint32_t *b = word(SWD_BOX_BASE);
	b[0] = SWD_BOX_MAGIC;
	b[1] = 1;
	b[2] = LOG_BASE;
	b[3] = CONSOLE + 2 * SWD_LOG_RECORD;
	b[8] = SWD_BOX_IN_SIZE;
	b[9] = SWD_BOX_OUT_SIZE;
	uint32_t *h = word(LOG_BASE);
	h[0] = SWD_LOG_SIG;
	h[1] = 3;
	h[2] = 9;
	memcpy(word(LOG_BASE + 12 + CAP - 6), "abcdef", 6);
	memcpy(word(LOG_BASE + 12), "ghi", 3);
	h = word(LOG_BASE + CONSOLE);
	h[0] = SWD_LOG_SIG;
	h[2] = 5;
	memcpy(h + 3, "fault", 5);
}

static char text[MCU_BB_TEXT_MAX], line[160];

static int capture(uint32_t sp, uint32_t seq)
{
	regs[13] = sp;
	regs[14] = 0x1a2c1;
	regs[15] = 0x1a2b4;
	halted = false;
	running_reads = stray_reads = log_reads = 0;
	return mcu_bb_capture(&link, "fault", seq, text, sizeof text, line, sizeof line);
}

int main(void)
{
	uint32_t from;
	CHECK(mcu_bb_stack(0x1004e002u, &from) == MCU_BB_STACK && from == 0x1004e000u);
	CHECK(mcu_bb_stack(SWD_SRAM_END - 8, &from) == 8);
	CHECK(mcu_bb_stack(0x0000c000u, &from) == 0 && mcu_bb_stack(0, &from) == 0 &&
	      mcu_bb_stack(SWD_SRAM_BASE - 4, &from) == 0 &&
	      mcu_bb_stack(SWD_SRAM_END, &from) == 0);
	CHECK(!strcmp(mcu_bb_name(0), "/mcu-crash-0.txt") &&
	      !strcmp(mcu_bb_name(1), "/mcu-crash-1.txt") &&
	      !strcmp(mcu_bb_name(2), "/mcu-crash-0.txt"));

	/* Our firmware: registers, fault status, stack, record and the
	 * log's end across the ring's wrap. */
	box_init();
	*word(0x1004e000u) = 0xdeadbeef;
	int n = capture(0x1004e000u, 3);
	CHECK(n > 0 && (unsigned)n == strlen(text) && halted && !running_reads && !stray_reads);
	CHECK(strstr(text, "mcu fault, capture 3\n") && strstr(text, "pc    0001a2b4") &&
	      strstr(text, "cfsr  00008200") && strstr(text, "hfsr  40000000"));
	CHECK(strstr(text, "stack from 1004e000:\ndeadbeef 00000000"));
	CHECK(strstr(text, "--- fault record:\nfault\n") && strstr(text, "abcdefghi"));
	CHECK(!strcmp(line, "mcu: fault, pc=0001a2b4 lr=0001a2c1 sp=1004e000 cfsr=00008200 "
			    "hfsr=40000000, saved in /mcu-crash-1.txt"));

	/* Halted in the handler of a fault: the fault's place from the
	 * record heads the file and the log line, the stack is the one it
	 * had, and the halted registers stay in the file. */
	box_init();
	static const char rec[] = "====       1.000000-D\nhardfault pc=0001e81a lr=0001e819 "
				  "sp=1004e100 cfsr=00010000\nr0=00000000\n";
	uint32_t *h = word(LOG_BASE + CONSOLE);
	h[2] = sizeof rec - 1;
	memcpy(h + 3, rec, sizeof rec - 1);
	*word(0x1004e100u) = 0xfeedf00d;
	regs[16] = 0x81000003u;
	n = capture(0x1004e000u, 0);
	static const char head[] = "mcu fault, capture 0\nhardfault at pc=0001e81a lr=0001e819 "
				   "sp=1004e100, halted in its handler\nr0 ";
	CHECK(n > 0 && !strncmp(text, head, sizeof head - 1) && strstr(text, "pc    0001a2b4") &&
	      strstr(text, "stack from 1004e100:\nfeedf00d"));
	CHECK(!strcmp(line, "mcu: fault (hardfault), pc=0001e81a lr=0001e819 sp=1004e100 "
			    "cfsr=00008200 hfsr=40000000, saved in /mcu-crash-0.txt"));
	/* Not in a handler: the record is an earlier one's. */
	regs[16] = 0x61000000u;
	n = capture(0x1004e000u, 0);
	CHECK(n > 0 && !strstr(text, "halted in its handler") && strstr(line, "pc=0001a2b4") &&
	      strstr(text, "stack from 1004e000:"));
	regs[16] = 0;

	/* An sp in the boot loader's flash or nowhere: no stack read. */
	n = capture(0x0000c000u, 0);
	CHECK(n > 0 && !stray_reads && strstr(text, "stack: sp 0000c000 is outside SRAM"));
	n = capture(0xfffffff0u, 0);
	CHECK(n > 0 && !stray_reads && strstr(text, "outside SRAM"));

	/* The stock firmware or a box of another version: no log read. */
	*word(SWD_BOX_BASE) = 0x12345678;
	n = capture(0x1004e000u, 0);
	CHECK(n > 0 && !log_reads && strstr(text, "box: no firmware console") &&
	      !strstr(text, "fault record"));
	box_init();
	word(SWD_BOX_BASE)[1] = 2;
	n = capture(0x1004e000u, 0);
	CHECK(n > 0 && !log_reads && strstr(text, "another version"));

	/* A core that will not halt is not read at all. */
	box_init();
	halt_fails = true;
	CHECK(capture(0x1004e000u, 0) == SWD_ERR_LINK && !running_reads && !stray_reads &&
	      strstr(line, "would not halt"));
	halt_fails = false;

	/* A link that stops answering after the halt: one failed read and
	 * no more tried. */
	box_init();
	reads = 0;
	fail_from = 4;
	n = capture(0x1004e000u, 0);
	CHECK(n > 0 && reads == fail_from && strstr(text, "registers: read failed") &&
	      strstr(text, "box: not read"));
	fail_from = 0;

	/* A slow one: nothing read once the capture's time is up. */
	box_init();
	read_us = 10000;
	n = capture(0x1004e000u, 0);
	CHECK(n > 0 && clock_us >= MCU_BB_DEADLINE_US && strstr(text, "box: not read") &&
	      !log_reads);
	/* One that has the time for the record and a long log, but not
	 * for the stack after them. */
	box_init();
	word(LOG_BASE)[1] = 2100;
	word(LOG_BASE)[2] = 2048;
	memset(word(LOG_BASE + 12 + 52), 'x', 2048);
	memcpy(word(LOG_BASE + 12 + 2100 - 4), "end.", 4);
	read_us = 800;
	clock_us = 0;
	n = capture(0x1004e000u, 0);
	CHECK(n > 0 && strstr(text, "--- fault record:\nfault\n") && strstr(text, "xxend.") &&
	      strstr(text, "stack: not read"));
	read_us = 0;

	/* A small buffer is cut, not overrun. */
	char small[64];
	regs[13] = 0x1004e000u;
	halted = false;
	n = mcu_bb_capture(&link, "hang", 0, small, sizeof small, line, sizeof line);
	CHECK(n == (int)sizeof small - 1 && strlen(small) == sizeof small - 1);

	printf(failures ? "mcu_blackbox_test: %d failures\n" : "mcu_blackbox_test: ok\n", failures);
	return failures != 0;
}
