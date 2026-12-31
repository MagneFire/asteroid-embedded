/* The main loop is the firmware's own; it waits in cpu_idle, where the
 * window, the terminal and the adb port are looked at. */
#include "posix.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include "asteroid.h"
#include "soc/mmu.h"
#include "console/console.h"
#include "log.h"
#include "sched.h"
#include "settings.h"
#include "sim.h"

uint8_t *sim_ramoops;
uint8_t sim_ui_heap[UI_HEAP_SIZE] __attribute__((aligned(16)));
volatile unsigned irq_last;
const uint32_t *irq_frame;

struct sim_options sim;

static char **args;
static uint64_t start_ns, deadline_us;
static uint32_t ticks, period_ms = 1000;
static int32_t rtc_offset;
static bool woken, stdin_open;
static uint32_t wdt_bite_ms;

static uint64_t mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static uint64_t now_us(void)
{
	return (mono_ns() - start_ns) / 1000;
}

uint32_t time_ms(void)
{
	return (uint32_t)(now_us() / 1000);
}

uint32_t time_us(void)
{
	return (uint32_t)now_us();
}

uint64_t timer_count(void)
{
	return now_us();
}

uint32_t timer_hz(void)
{
	return 1000000;
}

uint32_t timer_ticks(void)
{
	return ticks;
}

void timer_set_period(uint32_t ms)
{
	period_ms = ms ? ms : 1;
}

void timer_next(uint32_t ms)
{
	deadline_us = now_us() + (uint64_t)(ms ? ms : 1) * 1000;
}

void delay_ms(uint32_t ms)
{
	usleep(ms * 1000);
}

void sim_wake(void)
{
	woken = true;
}

/* The wall clock in local time, as a watch set by a phone keeps it. */
static uint32_t host_local(void)
{
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	return (uint32_t)(t + tm.tm_gmtoff);
}

uint32_t rtc_read(void)
{
	return host_local() + (uint32_t)rtc_offset;
}

void rtc_write(uint32_t secs)
{
	rtc_offset = (int32_t)(secs - host_local());
	/* For the next start, as a watch's RTC keeps running. */
	char v[16];
	snprintf(v, sizeof v, "%ld", (long)rtc_offset);
	setenv("ASTEROID_SIM_RTC", v, 1);
}

bool rtc_is_valid(void)
{
	return true;
}

static void term_out(const char *s, size_t n, void *ctx)
{
	fwrite(s, 1, n, stdout);
	fflush(stdout);
}

static size_t term_room(void *ctx)
{
	return 4096;
}

static void log_sink(const char *s, size_t n)
{
	fwrite(s, 1, n, stderr);
}

/* Lines wait here while the console runs a command, as a script or a
 * paste would otherwise find it busy. */
static char typed[4096];
static size_t typed_len;

static void feed_console(void)
{
	while (typed_len && !console_is_busy()) {
		char *nl = memchr(typed, '\n', typed_len);
		if (!nl)
			return;
		size_t n = (size_t)(nl - typed) + 1;
		console_input(typed, n);
		memmove(typed, typed + n, typed_len - n);
		typed_len -= n;
	}
}

static void read_stdin(void)
{
	if (typed_len == sizeof typed)
		return;
	ssize_t n = read(STDIN_FILENO, typed + typed_len, sizeof typed - typed_len);
	if (n > 0) {
		typed_len += (size_t)n;
	} else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
		stdin_open = false;
		if (typed_len && typed[typed_len - 1] != '\n' && typed_len < sizeof typed)
			typed[typed_len++] = '\n';
	}
}

static void pump(int ms)
{
	struct pollfd fds[8];
	unsigned n = 0;
	bool term = stdin_open && typed_len < sizeof typed;
	if (term)
		fds[n++] = (struct pollfd){ .fd = STDIN_FILENO, .events = POLLIN };
	unsigned first_adb = n;
	n += adb_tcp_fds(fds + n, ARRAY_SIZE(fds) - n);
	if (sim_window_pump()) {
		ms = 0;
		woken = true;
	}
	if (poll(fds, n, ms) > 0) {
		if (term && fds[0].revents)
			read_stdin();
		adb_tcp_ready(fds + first_adb, n - first_adb);
	}
	if (sim_window_pump())
		woken = true;
	sim_board_poll();
	size_t waiting = typed_len;
	feed_console();
	if (typed_len != waiting)
		woken = true;
}

/* SDL has nothing to poll on, so the window is looked at every 8 ms. */
void cpu_idle(bool deep)
{
	while (!woken && !sched_has_pending()) {
		int64_t left = (int64_t)(deadline_us - now_us());
		if (left <= 0)
			break;
		pump(left > 8000 ? 8 : (int)((left + 999) / 1000));
	}
	if ((int64_t)(deadline_us - now_us()) <= 0) {
		ticks++;
		deadline_us = now_us() + (uint64_t)period_ms * 1000;
	}
	woken = false;
}

void sim_poll(void)
{
	pump(0);
}

bool cpu_idle_init(void)
{
	return true;
}

void cpu_idle_limit(enum idle_level level)
{
}

void cpu_idle_stats(uint32_t *collapses, uint32_t *cluster_collapses, uint32_t *bailouts)
{
	*collapses = *cluster_collapses = *bailouts = 0;
}

static void map_ramoops(void)
{
	char path[512];
	int state_fd = open(sim_get_state_path("ramoops.bin", path, sizeof path),
			    O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (state_fd >= 0 && ftruncate(state_fd, RAMOOPS_SIZE) == 0) {
		void *mapped =
			mmap(NULL, RAMOOPS_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, state_fd, 0);
		if (mapped != MAP_FAILED)
			sim_ramoops = mapped;
	}
	if (state_fd >= 0)
		close(state_fd);
}

const char *sim_get_state_path(const char *name, char *buf, unsigned size)
{
	snprintf(buf, size, "%s/%s", sim.state, name);
	return buf;
}

void soc_init(void)
{
	log_set_sink(log_sink);
}

void soc_board_init(void)
{
}

/* After console_init, which main calls just before usb_init. */
void sim_console_start(void)
{
	/* Not O_NONBLOCK: on a terminal that would reach stdout, stderr and
	 * the shell too. */
	stdin_open = fcntl(STDIN_FILENO, F_GETFL) >= 0;
	console_attach(term_out, term_room, NULL, false);
}

const char *boot_get_reason(void)
{
	const char *r = getenv("ASTEROID_SIM_BOOT");
	return r ? r : "power on";
}

static __attribute__((noreturn)) void restart(const char *why)
{
	alarm(0);
	fflush(stdout);
	setenv("ASTEROID_SIM_BOOT", why, 1);
	sim_window_close();
	adb_tcp_close();
	execvp(args[0], args);
	perror("execvp");
	exit(1);
}

void reboot(void)
{
	settings_flush();
	boot_stage(BOOT_STAGE("end "));
	restart(reboot_target == REBOOT_BOOTLOADER ? "bootloader" : "reboot");
}

int soc_dload_mode(bool on)
{
	return -ENODEV;
}

int soc_ram_boot(const uint8_t *kernel)
{
	return -ENODEV;
}

void power_off_arm(void)
{
	settings_flush();
	log_printf("power off\n");
	exit(0);
}

void wdt_arm(uint32_t bark_ms, uint32_t bite_ms, void (*bark)(void))
{
	wdt_bite_ms = bite_ms * 10;
	wdt_feed();
}

void wdt_feed(void)
{
	if (wdt_bite_ms)
		alarm((wdt_bite_ms + 999) / 1000);
}

void wdt_stop(void)
{
	alarm(0);
	wdt_bite_ms = 0;
}

void wdt_bark_handler(void)
{
}

void irq_enable(void)
{
}

uint32_t irq_save(void)
{
	return 0;
}

void irq_restore(uint32_t s)
{
}

void cpu_clock_log(void)
{
}

void cpu_clock_set_mode(enum cpu_clock_mode mode)
{
}

bool cpu_clock_is_slow(void)
{
	return false;
}

void cpu_clock_park(void)
{
}

void cpu_clock_unpark(void)
{
}

void dcache_clean_range(const void *addr, uint32_t size)
{
}

bool burst_draw_begin(void)
{
	return false;
}

void burst_draw_end(bool fast, uint32_t draw_us)
{
}

void burst_leave(void)
{
}

static void clean_exit(void)
{
	boot_stage(BOOT_STAGE("end "));
}

static void usage(const char *me)
{
	fprintf(stderr,
		"usage: %s [options]\n"
		"  --size WxH      the screen (default 402x476)\n"
		"  --round         a round screen\n"
		"  --scale N       window pixels per screen pixel (default 1)\n"
		"  --state DIR     where the store and the log are kept (default build/sim/state)\n"
		"  --adb PORT      adb over TCP on 127.0.0.1:PORT, 0 for none (default 5555)\n"
		"  --headless      no window\n"
		"\n"
		"in the window:\n"
		"  left button     touch\n"
		"  right button    power button\n"
		"  wheel           crown\n",
		me);
	exit(2);
}

static void parse(int argc, char **argv)
{
	sim.width = 402;
	sim.height = 476;
	sim.scale = 1;
	sim.adb_port = 5555;
	sim.state = "build/sim/state";
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
		if (!strcmp(a, "--size") && v && sscanf(v, "%ux%u", &sim.width, &sim.height) == 2)
			i++;
		else if (!strcmp(a, "--round"))
			sim.round = true;
		else if (!strcmp(a, "--scale") && v && (sim.scale = atoi(v)) > 0)
			i++;
		else if (!strcmp(a, "--state") && v)
			sim.state = argv[++i];
		else if (!strcmp(a, "--adb") && v)
			sim.adb_port = atoi(argv[++i]);
		else if (!strcmp(a, "--headless"))
			sim.headless = true;
		else
			usage(argv[0]);
	}
	if (sim.width < 64 || sim.height < 64 || sim.width > 1024 || sim.height > 1024)
		usage(argv[0]);
}

void firmware_main(uint32_t machtype, const void *fdt);

int main(int argc, char **argv)
{
	start_ns = mono_ns();
	parse(argc, argv);
	args = argv;
	const char *rtc = getenv("ASTEROID_SIM_RTC");
	if (rtc)
		rtc_offset = (int32_t)strtol(rtc, NULL, 10);
	mkdir(sim.state, 0755);
	/* boot_stage writes to it before soc_init. */
	map_ramoops();
	atexit(clean_exit);
	signal(SIGPIPE, SIG_IGN);
	setvbuf(stderr, NULL, _IOLBF, 0);
	sim_board_setup();
	firmware_main(0, NULL);
	return 0;
}
