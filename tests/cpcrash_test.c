/* The CP's crash summary read from a fake of its RAM. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *fake;
#define CP_MEM(pa) ((const volatile uint8_t *)(fake + ((pa) - CP_RAM_BASE)))
#include "cpcrash.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static char said[8][200];
static unsigned n_said;

static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (n_said < 8)
		vsnprintf(said[n_said++], sizeof said[0], fmt, ap);
	va_end(ap);
}

static void put_word(uint32_t pa, uint32_t v)
{
	memcpy(fake + (pa - CP_RAM_BASE), &v, 4);
}

static void put_string(uint32_t pa, const char *s)
{
	memcpy(fake + (pa - CP_RAM_BASE), s, strlen(s) + 1);
}

static void summary(uint32_t at, const uint32_t w[CS_WORDS])
{
	for (unsigned i = 0; i < CS_WORDS; i++)
		put_word(at + 4 * i, w[i]);
}

static void valid(void)
{
	const uint32_t at = 0x81137544, regs = 0x81140000;
	const uint32_t w[CS_WORDS] = { [CS_REASON] = 0x81000000, [CS_FILE] = 0x81000100,
				       [CS_LINE] = 1234,         [CS_VALUE] = 0xdeadbeef,
				       [CS_THREAD] = 0x81000200, [CS_TIME] = 98765,
				       [CS_SAVE_REG_AREA] = regs };
	summary(at, w);
	put_string(0x81000000, "Data abort");
	put_string(0x81000100, "drv\tpm.c");
	memset(fake + (0x81000200 - CP_RAM_BASE), 'x', 80);
	for (uint32_t i = 0; i < 20; i++)
		put_word(regs + 4 * i, 0x1000 + i);

	n_said = 0;
	cp_crash_print(at, say);
	CHECK(n_said == 4);
	CHECK(!strcmp(said[0], "modem: crash summary 81137544: reason \"Data abort\", file "
			       "\"drv.pm.c\", line 1234\n"));
	char thread[80];
	snprintf(thread, sizeof thread, "thread \"%.60s\", time 98765\n",
		 "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
	CHECK(strstr(said[1], "value 3735928559/0xdeadbeef, ") && strstr(said[1], thread));
	CHECK(!strcmp(said[2], "modem: crash regs 81140000: 00001000 00001001 00001002 00001003 "
			       "00001004 00001005 00001006 00001007 00001008 00001009\n"));
	CHECK(strstr(said[3], "regs 81140028: 0000100a") && strstr(said[3], " 00001013\n"));
}

static void out_of_range(void)
{
	const uint32_t at = 0x81dfffc0;
	const uint32_t w[CS_WORDS] = {
		[CS_REASON] = 0x7ffffff0, [CS_FILE] = 0x81e00000, [CS_LINE] = 7,
		[CS_VALUE] = 1,           [CS_TIME] = 3,          [CS_SAVE_REG_AREA] = 0x81dfffd0
	};
	summary(at, w);

	n_said = 0;
	cp_crash_print(at, say);
	CHECK(n_said == 3);
	CHECK(strstr(said[0], "reason 7ffffff0, file 81e00000, line 7\n"));
	CHECK(strstr(said[1], "thread 00000000,"));
	CHECK(!strcmp(said[2], "modem: crash regs 81dfffd0 not in CP RAM\n"));

	put_string(0x81dffffc, "end");
	put_word(at + 4 * CS_THREAD, 0x81dffffc);
	n_said = 0;
	cp_crash_print(at, say);
	CHECK(strstr(said[1], "thread \"end\","));

	n_said = 0;
	cp_crash_print(0x81dfffd0, say);
	cp_crash_print(0x81137546, say);
	cp_crash_print(0x9d000000, say);
	CHECK(n_said == 3 && !strcmp(said[0], "modem: crash summary 81dfffd0 not in CP RAM\n") &&
	      strstr(said[1], "81137546 not") && strstr(said[2], "9d000000 not"));
}

int main(void)
{
	fake = calloc(1, CP_MEM_END - CP_RAM_BASE);
	if (!fake)
		return 1;
	valid();
	out_of_range();
	free(fake);
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
