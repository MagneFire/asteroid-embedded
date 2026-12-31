/* Each boot is a child process over a shared RAM log and store. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include "asteroid.h"
#include "storage/storage.h"
#include "log.h"
#include "check.h"

static uint8_t *ram;

/* unistd.h declares a reboot of its own. */
pid_t fork(void);
void _exit(int status);

#undef RAMOOPS_CONSOLE_BASE
#undef RAMOOPS_RECORD_BASE
#undef RAMOOPS_STAGE_BASE
#define RAMOOPS_CONSOLE_BASE ((uintptr_t)ram)
#define RAMOOPS_RECORD_BASE  (RAMOOPS_CONSOLE_BASE + RAMOOPS_CONSOLE_SIZE)
#define RAMOOPS_STAGE_BASE   (RAMOOPS_RECORD_BASE + RAMOOPS_RECORD_SIZE)
#define RAM_SIZE             (RAMOOPS_CONSOLE_SIZE + RAMOOPS_RECORD_SIZE + 64)

#include "../src/log.c"
#include "../src/storage/crashlog.c"

static struct shared {
	bool open;
	int fail, sets;
	uint32_t rtc;

	struct {
		char key[KV_KEY_MAX + 1];
		unsigned len;
		char val[KV_VALUE_MAX + 1];
	} e[8];

	char said[4096];
} *kv;

const char build_id[] = "test1234";

uint32_t rtc_read(void)
{
	return kv->rtc;
}

bool rtc_is_valid(void)
{
	return kv->rtc != 0;
}

const char *boot_get_reason(void)
{
	return "software POI";
}

static int find_key(const char *key)
{
	for (int i = 0; i < 8; i++)
		if (!strcmp(kv->e[i].key, key))
			return i;
	return -1;
}

int kv_get(const char *key, void *buf, unsigned size)
{
	if (!kv->open)
		return -EIO;
	int i = find_key(key);
	if (i < 0)
		return KV_NOT_FOUND;
	memcpy(buf, kv->e[i].val, kv->e[i].len < size ? kv->e[i].len : size);
	return (int)kv->e[i].len;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	kv->sets++;
	if (kv->fail)
		return kv->fail;
	if (len > KV_VALUE_MAX)
		return -EINVAL;
	int i = find_key(key);
	if (i < 0)
		i = find_key("");
	snprintf(kv->e[i].key, sizeof kv->e[i].key, "%s", key);
	memcpy(kv->e[i].val, val, len);
	kv->e[i].val[len] = 0;
	kv->e[i].len = len;
	return 0;
}

int kv_del(const char *key)
{
	int i = find_key(key);
	if (i < 0)
		return KV_NOT_FOUND;
	memset(&kv->e[i], 0, sizeof kv->e[i]);
	return 0;
}

static const char *value(const char *key)
{
	int i = find_key(key);
	return i < 0 ? NULL : kv->e[i].val;
}

static unsigned keys(void)
{
	unsigned n = 0;
	for (int i = 0; i < 8; i++)
		n += kv->e[i].key[0] != 0;
	return n;
}

static void say(const char *fmt, ...)
{
	size_t at = strlen(kv->said);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(kv->said + at, sizeof kv->said - at, fmt, ap);
	va_end(ap);
}

static void boot(void (*fn)(void))
{
	fflush(stdout);
	pid_t pid = fork();
	if (!pid) {
		fn();
		fflush(stdout);
		_exit(failures ? 1 : 0);
	}
	int st = 0;
	waitpid(pid, &st, 0);
	if (!WIFEXITED(st) || WEXITSTATUS(st))
		failures++;
}

static void start(void)
{
	boot_stage(BOOT_STAGE("main"));
	boot_stage(BOOT_STAGE("log "));
	log_init();
	boot_stage(BOOT_STAGE("up  "));
	log_printf("asteroid-embedded %s up\n", build_id);
}

static void lines(unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		log_printf("line %u of the previous boot\n", i);
}

static void prev_clean(void)
{
	start();
	lines(5);
	boot_stage(BOOT_STAGE("end "));
}

static void prev_fault(void)
{
	start();
	lines(5);
	const char *rec = "dabt pc=c0001234 lr=c0005678 sp=c0ffee00 build=test1234\n"
			  "r0=00000000 r1=00000001 r2=00000002 r3=00000003\n";
	log_puts("\n!!! ");
	log_puts(rec);
	CHECK(!log_has_record());
	log_record(rec);
	CHECK(log_has_record());
	boot_stage(BOOT_STAGE("end "));
}

static void prev_long_fault(void)
{
	start();
	lines(40);
	char rec[RAMOOPS_RECORD_SIZE];
	memset(rec, 'x', sizeof rec - 2);
	rec[sizeof rec - 2] = '\n';
	rec[sizeof rec - 1] = 0;
	log_puts("\n!!! ");
	log_puts(rec);
	log_record(rec);
}

static void prev_hang(void)
{
	start();
	lines(5);
}

static void prev_chatty(void)
{
	start();
	lines(400);
}

static void prev_early(void)
{
	boot_stage(BOOT_STAGE("main"));
	boot_stage(BOOT_STAGE("mmu "));
}

static void next(void)
{
	start();
	for (uint32_t t = 0; t < 4 * RETRY_MS; t += 100)
		crashlog_poll(t);
}

static void next_store_late(void)
{
	start();
	kv->open = false;
	crashlog_poll(0);
	CHECK(!kv->sets);
	crashlog_poll(100);
	kv->open = true;
	crashlog_poll(RETRY_MS);
	crashlog_poll(2 * RETRY_MS);
}

static void reset_store(void)
{
	memset(kv, 0, sizeof *kv);
	kv->open = true;
	kv->rtc = 100000;
}

static const char *tail_of(const char *v)
{
	const char *t = strstr(v, "--\n");
	return t ? t + 3 : "";
}

static void test_cold_and_corrupt(void)
{
	memset(ram, 0xa5, RAM_SIZE);
	reset_store();
	boot(next);
	CHECK(kv->sets == 0);
	CHECK(keys() == 0);
	boot(prev_hang);
	volatile struct zone *z = (volatile struct zone *)(uintptr_t)RAMOOPS_CONSOLE_BASE;
	z->start = CONSOLE_CAP + 5;
	boot(next);
	CHECK(kv->sets == 0);
}

static void test_clean_not_saved(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_clean);
	boot(next);
	CHECK(kv->sets == 0);
	CHECK(keys() == 0);
}

static void test_fault_saved(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_clean);
	boot(prev_fault);
	boot(next);
	CHECK(kv->sets == 1);
	const char *v = value("crash.0");
	CHECK(v != NULL);
	if (!v)
		return;
	if (getenv("VERBOSE"))
		printf("%s", v);
	CHECKF(!strncmp(v, "#1 100000 crc ", 14), "%s", v);
	CHECK(strstr(v, " fault, software POI, test1234\n") != NULL);
	CHECK(strstr(v, "\ndabt pc=c0001234 ") != NULL);
	CHECK(strstr(v, "r3=00000003\n--\n") != NULL);
	const char *t = tail_of(v);
	CHECKF(t[0] == '[', "%s", t);
	CHECK(strstr(t, "line 4 of the previous boot\n") != NULL);
	CHECK(t[strlen(t) - 1] == '\n');
	CHECK(!strstr(t, "!!!"));
	CHECK(strlen(v) <= CRASH_MAX);
}

static void test_duplicate_and_once(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_fault);
	static uint8_t copy[RAM_SIZE];
	memcpy(copy, ram, RAM_SIZE);
	boot(next);
	CHECK(kv->sets == 1);
	memcpy(ram, copy, RAM_SIZE);
	kv->rtc += 10 * CRASH_GAP_S;
	boot(next);
	CHECK(kv->sets == 1);
	CHECK(keys() == 1);
}

static void test_hang_gap_and_rotation(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_hang);
	boot(next);
	CHECK(kv->sets == 1);
	const char *v = value("crash.0");
	CHECK(v && strstr(v, " reset while running, ") != NULL);
	CHECK(v && !strncmp(strchr(v, '\n') + 1, "--\n", 3));
	boot(prev_hang);
	kv->rtc += CRASH_GAP_S - 1;
	boot(next);
	CHECK(kv->sets == 1);
	for (unsigned i = 2; i <= 5; i++) {
		boot(prev_hang);
		kv->rtc += CRASH_GAP_S;
		boot(next);
		CHECK(kv->sets == (int)i);
	}
	CHECK(keys() == CRASH_KEEP);
	const char *a = value("crash.0"), *b = value("crash.1");
	CHECKF(a && !strncmp(a, "#5 ", 3), "%s", a);
	CHECKF(b && !strncmp(b, "#4 ", 3), "%s", b);
	kv->said[0] = 0;
	crashlog_command("", say);
	char *four = strstr(kv->said, "crash.1:\n#4 "), *five = strstr(kv->said, "crash.0:\n#5 ");
	CHECKF(four && five && four < five, "%s", kv->said);
	crashlog_command("clear", say);
	CHECK(keys() == 0);
	kv->said[0] = 0;
	crashlog_command("", say);
	CHECK(!strcmp(kv->said, "no crashes saved\n"));
}

static bool starts(const char *key, const char *n, const char *why)
{
	const char *v = value(key);
	return v && !strncmp(v, n, strlen(n)) && strstr(v, why) && strstr(v, why) < strchr(v, '\n');
}

static void test_stronger_replaces(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_hang);
	boot(next);
	boot(prev_hang);
	kv->rtc += CRASH_GAP_S;
	boot(next);
	CHECK(kv->sets == 2);
	boot(prev_early);
	kv->rtc += 10;
	boot(next);
	CHECK(kv->sets == 3);
	CHECKF(starts("crash.1", "#3 ", " stopped at mmu , "), "%s", value("crash.1"));
	boot(prev_fault);
	kv->rtc += 10;
	boot(next);
	CHECK(kv->sets == 4);
	CHECK(keys() == CRASH_KEEP);
	CHECKF(starts("crash.1", "#4 ", " fault, "), "%s", value("crash.1"));
	CHECKF(starts("crash.0", "#1 ", " reset while running, "), "%s", value("crash.0"));
}

static void test_weaker_dropped(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_fault);
	boot(next);
	CHECK(kv->sets == 1);
	void (*prev[])(void) = { prev_long_fault, prev_early, prev_hang };
	for (unsigned i = 0; i < 3; i++) {
		boot(prev[i]);
		kv->rtc += 60;
		boot(next);
		CHECK(kv->sets == 1);
	}
	CHECK(keys() == 1);
	CHECKF(starts("crash.0", "#1 ", " fault, "), "%s", value("crash.0"));
	boot(prev_hang);
	kv->rtc += CRASH_GAP_S;
	boot(next);
	CHECK(kv->sets == 2);
	CHECKF(starts("crash.1", "#2 ", " reset while running, "), "%s", value("crash.1"));
}

static void test_no_rtc(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	kv->rtc = 0;
	void (*prev[])(void) = { prev_hang,  prev_hang,  prev_early,
				 prev_early, prev_fault, prev_long_fault };
	int sets[] = { 1, 1, 2, 2, 3, 3 };
	for (unsigned i = 0; i < 6; i++) {
		boot(prev[i]);
		boot(next);
		CHECKF(kv->sets == sets[i], "boot %u: %d", i, kv->sets);
	}
	CHECK(keys() == 1);
	CHECKF(starts("crash.0", "#3 0 ", " fault, "), "%s", value("crash.0"));
	boot(prev_hang);
	kv->rtc = 100000;
	boot(next);
	CHECK(kv->sets == 4);
	CHECKF(starts("crash.1", "#4 100000 ", " reset while running, "), "%s", value("crash.1"));
}

static void test_bounds(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_chatty);
	boot(next);
	const char *v = value("crash.0");
	CHECK(v != NULL);
	if (v) {
		CHECKF(strlen(v) <= CRASH_MAX && strlen(v) > CRASH_MAX - 64, "%zu", strlen(v));
		const char *t = tail_of(v);
		CHECKF(t[0] == '[', "%s", t);
		CHECK(strstr(t, "line 399 of the previous boot\n") != NULL);
		CHECK(!strstr(t, "line 300 of"));
	}
	boot(prev_long_fault);
	kv->rtc += CRASH_GAP_S;
	boot(next);
	v = value("crash.1");
	CHECK(v != NULL);
	if (v) {
		CHECK(strlen(v) <= CRASH_MAX);
		const char *t = tail_of(v);
		CHECKF(strstr(t, "line 39 of the previous boot\n") != NULL, "%s", t);
		CHECK(!strstr(t, "xxx"));
	}
}

static void test_early_stop(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_clean);
	boot(prev_early);
	boot(next);
	const char *v = value("crash.0");
	CHECK(v && strstr(v, " stopped at mmu , ") != NULL);
	CHECK(v && strstr(tail_of(v), "line 4 of") != NULL);
}

static void test_store_late_and_failing(void)
{
	memset(ram, 0, RAM_SIZE);
	reset_store();
	boot(prev_hang);
	boot(next_store_late);
	CHECK(kv->sets == 1);
	CHECK(value("crash.0") != NULL);
	boot(prev_hang);
	kv->rtc += CRASH_GAP_S;
	kv->fail = -EIO;
	boot(next);
	CHECK(kv->sets == 1 + TRIES);
}

int main(void)
{
	ram = mmap(NULL, RAM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	kv = mmap(NULL, sizeof *kv, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (ram == MAP_FAILED || kv == MAP_FAILED)
		return 1;
	test_cold_and_corrupt();
	test_clean_not_saved();
	test_fault_saved();
	test_duplicate_and_once();
	test_hang_gap_and_rotation();
	test_stronger_replaces();
	test_weaker_dropped();
	test_no_rtc();
	test_bounds();
	test_early_stop();
	test_store_late_and_failing();
	printf("crashlog_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
