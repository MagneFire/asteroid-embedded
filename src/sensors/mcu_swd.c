/* beluga's Apollo3 over SWD on two of our GPIOs, from the console:
 * swdtool's commands without Linux, the files going through adb's RAM
 * files. Every SWD access runs from console_poll, in a command or its
 * continuation, never where USB input arrives: the shell's input is
 * only stored there. While the MCU is halted, reset or written the hub
 * driver leaves it alone. A flash stopped halfway leaves the core in a
 * loop in SRAM with its vector page erased, and the hub driver is kept
 * off it until a flash or restore completes, as a reset would start an
 * image that is not there. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "console/console.h"
#include "usb/adb.h"
#include "lib/crc32.h"
#include "lib/swd.h"
#include "lib/swd_box.h"
#include "lib/swd_dp.h"
#include "swd_phy.h"
#include "hub.h"
#include "mcu_blackbox.h"
#include "mcu_swd.h"

#define PINS          (board->hub_pins)
#define CPUID         0xe000ed00u
#define CPUID_M4      0x410fc240u /* without the revision */
#define IMAGE_FILE    "/mcu.bin"
#define FLASH_FILE    "/mcu.flash"
#define INFO0_FILE    "/mcu.info0"
#define MANIFEST_FILE "/mcu.manifest"
#define RAM_FILE      "/mcu.ram"
#define NOR_FILE      "/mcu.nor"
#define NOR_WAIT_MS   2000u
#define FILE_MODE     0100644u
#define CHUNK         4096u
#define SHOW_EVERY    0x20000u
#define PEEK_MAX      4096u
#define FOLLOW_MS     200u
#define SHELL_MS      20u
#define LEAVE_MS      500u
#define BOOT_US       100000u
#define SHELL_IN      256u
#define RESET_HIGH_MS 10u
#define RESET_LOW_MS  50u
#define CAPTURE_US    50000u

static say_fn say;
static struct swd_dp debug_port;
static struct swd_link link;
static bool open, refused, held, parked, ram_running;
static struct adb_file *pinned;
static uint32_t buf_a[CHUNK / 4], buf_b[CHUNK / 4];
static uint32_t captures;

static bool mcu_swd_available(void)
{
	return board->hub == &hub_snshub && PINS.swdclk && PINS.swdio;
}

static void hold(void)
{
	if (!held)
		snshub_hold(true);
	held = true;
}

static bool pin(struct adb_file *f)
{
	if (!adb_fs_pin(f, true)) {
		say("mcu: refused: %s is still being pushed\n", f->name);
		return false;
	}
	pinned = f;
	return true;
}

/* A target that did not answer as ours only has the link's power
 * requests dropped, without a write to its core. */
static void link_close(void)
{
	if (open) {
		if (refused)
			swd_dp_disconnect(&debug_port);
		else if (swd_end(&link))
			say("mcu: could not end the debug session cleanly: try mcu reset\n");
		swd_phy_close();
		open = false;
	}
	if (pinned) {
		adb_fs_pin(pinned, false);
		pinned = NULL;
	}
}

static void session_close(void)
{
	link_close();
	if (held && !parked && !ram_running) {
		snshub_hold(false);
		held = false;
	}
}

static bool session_open(void)
{
	if (!mcu_swd_available()) {
		say("mcu: no SWD to the MCU on this watch\n");
		link_close();
		return false;
	}
	debug_port.wait_us = SWD_DP_WAIT_US;
	int ret = swd_dp_connect(&debug_port, swd_phy_open(PINS.swdclk, PINS.swdio));
	swd_dp_link(&debug_port, &link);
	open = true;
	refused = false;
	uint32_t id = 0;
	if (!ret)
		ret = swd_read(&link, CPUID, &id);
	if (ret || (id & 0xfffffff0u) != CPUID_M4)
		refused = true;
	if (ret) {
		say("mcu: no SWD link (%d)\n", ret);
		link_close();
		return false;
	}
	if (refused) {
		say("mcu: refused: CPUID %08lx is not a Cortex-M4\n", id);
		link_close();
		return false;
	}
	return true;
}

/* An image that will not halt, or keeps the core in the boot ROM, is
 * stopped in the boot loader instead, before it runs. */
static bool take(void)
{
	int ret = swd_take(&link);
	if ((ret == SWD_ERR_LINK || ret == SWD_ERR_IN_ROM) && !swd_reset_halt(&link)) {
		say("mcu: halted in the boot loader after a reset\n");
		ret = swd_take(&link);
	}
	if (ret == SWD_ERR_WATCHDOG)
		say("mcu: refused: the watchdog is locked on and would reset the chip midway\n");
	else if (ret == SWD_ERR_IN_ROM)
		say("mcu: refused: the core keeps halting inside the boot ROM\n");
	else if (ret)
		say("mcu: could not halt the core\n");
	return !ret;
}

/* Our firmware stays out of deep sleep while debug is on, so reads of
 * a running core keep working; never a halt. */
static bool debug_on(void)
{
	if (swd_unmask(&link) || swd_debug_enable(&link)) {
		say("mcu: could not turn debug on\n");
		return false;
	}
	return true;
}

/* A reset from a halt, the boot loader given time to start the image. */
static void restart(void)
{
	if (swd_reset(&link))
		say("mcu: reset failed: try mcu reset\n");
	link.sleep_us(link.ctx, BOOT_US);
}

static void to_console(const char *s, size_t n, void *ctx)
{
	console_write(s, n);
}

static bool parse_u32(const char **p, uint32_t *v)
{
	const char *s = *p;
	while (*s == ' ')
		s++;
	char *end;
	if (!*s)
		return false;
	*v = (uint32_t)strtoul(s, &end, 0);
	if (end == s || (*end && *end != ' '))
		return false;
	*p = end;
	return true;
}

static const char *word_arg(const char *p, const char *fallback)
{
	while (*p == ' ')
		p++;
	return *p ? p : fallback;
}

static void cmd_probe(void)
{
	static const struct {
		const char *name;
		uint32_t addr;
	} regs[] = {
		{ "CPUID", CPUID },
		{ "DHCSR", SWD_DHCSR },
		{ "DEMCR", 0xe000edfcu },
		{ "CHIPPN", 0x40020000u },
		{ "CHIPREV", 0x4002000cu },
		{ "BOOTLOADER", 0x400201a0u },
		{ "FLASHWPROT0", 0x400203a0u },
		{ "FLASHRPROT0", 0x400203b0u },
		{ "RSTGEN STAT", 0x4ffff000u },
		{ "WDT CFG", SWD_WDT_CFG },
		{ "INFO0 SECURITY", SWD_INFO0_BASE + 0x10 },
		{ "flash 0xc000", 0xc000 },
		{ "flash 0xc004", 0xc004 },
		{ "SWD box", SWD_BOX_BASE },
	};

	if (!session_open())
		return;
	say("DPIDR           %08lx\n", debug_port.dpidr);
	for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
		uint32_t v;
		if (swd_read(&link, regs[i].addr, &v))
			say("%-15s %08lx  read failed\n", regs[i].name, regs[i].addr);
		else
			say("%-15s %08lx  %08lx\n", regs[i].name, regs[i].addr, v);
	}
	session_close();
}

static void cmd_status(void)
{
	if (!mcu_swd_available()) {
		say("mcu: no SWD to the MCU on this watch\n");
		return;
	}
	say("mcu: SWD on gpio %u (clock) and %u (data) at %lu kHz\n", PINS.swdclk, PINS.swdio,
	    swd_phy_get_khz());
	say("mcu: last link DPIDR %08lx, %lu waits, %lu faults, %lu errors\n", debug_port.dpidr,
	    debug_port.waits, debug_port.faults, debug_port.errors);
	say("mcu: hub driver %s\n", snshub_is_held() ? "held" : "running");
	if (parked)
		say("mcu: the core is parked in SRAM: flash or restore before any reset\n");
	if (ram_running)
		say("mcu: an image runs from SRAM until mcu reset\n");
}

static void cmd_khz(const char *args)
{
	if (!mcu_swd_available()) {
		say("mcu: no SWD to the MCU on this watch\n");
		return;
	}
	uint32_t khz;
	if (*args && parse_u32(&args, &khz))
		swd_phy_set_khz(khz);
	else if (*args) {
		say("usage: mcu khz [%u-%u]\n", SWD_PHY_KHZ_MIN, SWD_PHY_KHZ_MAX);
		return;
	}
	say("mcu: SWD clock %lu kHz\n", swd_phy_get_khz());
}

/* Anything below the image area is the boot loader's, and reading it
 * faults the debug port until it is reconnected. */
static void cmd_peek(const char *args)
{
	uint32_t addr, len = 64;
	if (!parse_u32(&args, &addr) || (*args && !parse_u32(&args, &len)) || !len ||
	    len > PEEK_MAX) {
		say("usage: mcu peek <addr> [1-%u]\n", PEEK_MAX);
		return;
	}
	addr &= ~3u;
	len = (len + 3) & ~3u;
	if (addr < SWD_FLASH_FIRST || addr > UINT32_MAX - len) {
		say("mcu: refused: below %08lx is the boot loader's\n", (uint32_t)SWD_FLASH_FIRST);
		return;
	}
	if (!session_open())
		return;
	bool ok = debug_on();
	if (ok && swd_read_block(&link, addr, buf_a, len / 4)) {
		say("mcu: read failed\n");
		ok = false;
	}
	if (ok)
		for (uint32_t i = 0; i < len / 4; i += 4) {
			char line[64];
			int n = snprintf(line, sizeof line, "%08lx:", addr + 4 * i);
			for (uint32_t k = i; k < i + 4 && k < len / 4; k++)
				n += snprintf(line + n, sizeof line - (size_t)n, " %08lx",
					      buf_a[k]);
			say("%s\n", line);
		}
	session_close();
}

static void cmd_regs(void)
{
	static const char *const names[] = { "r0", "r1", "r2",   "r3",  "r4",  "r5",  "r6",
					     "r7", "r8", "r9",   "r10", "r11", "r12", "sp",
					     "lr", "pc", "xpsr", "msp", "psp" };

	static const struct {
		const char *name;
		uint32_t addr;
	} faults[] = { { "cfsr", 0xe000ed28u },
		       { "hfsr", 0xe000ed2cu },
		       { "dfsr", 0xe000ed30u },
		       { "mmfar", 0xe000ed34u },
		       { "bfar", 0xe000ed38u } };

	if (!session_open())
		return;
	bool was_halted = swd_is_halted(&link);
	if (!was_halted && swd_halt(&link)) {
		say("mcu: could not halt the core\n");
		session_close();
		return;
	}
	uint32_t v[ARRAY_SIZE(names)], special = 0;
	bool ok = true;
	for (unsigned i = 0; i < ARRAY_SIZE(names); i++)
		ok = ok && !swd_reg_read(&link, i, &v[i]);
	ok = ok && !swd_reg_read(&link, 20, &special);
	if (!was_halted)
		swd_run(&link);
	if (!ok) {
		say("mcu: register read failed\n");
		session_close();
		return;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(names); i++)
		say("%-5s %08lx%s", names[i], v[i], i % 4 == 3 ? "\n" : "  ");
	say("\ncontrol %02lx faultmask %lu basepri %02lx primask %lu\n", special >> 24 & 0xff,
	    special >> 16 & 1, special >> 8 & 0xff, special & 1);
	for (unsigned i = 0; i < ARRAY_SIZE(faults); i++) {
		uint32_t f;
		if (!swd_read(&link, faults[i].addr, &f))
			say("%-5s %08lx%s", faults[i].name, f,
			    i == ARRAY_SIZE(faults) - 1 ? "\n" : "  ");
	}
	session_close();
}

static void pin_reset(void)
{
	gpio_set(PINS.reset, 1);
	delay_ms(RESET_HIGH_MS);
	gpio_set(PINS.reset, 0);
	delay_ms(RESET_LOW_MS);
}

static void cmd_reset(void)
{
	if (parked) {
		say("mcu: refused: the vector page is erased, flash or restore first\n");
		return;
	}
	if (!mcu_swd_available()) {
		say("mcu: no SWD to the MCU on this watch\n");
		return;
	}
	hold();
	if (session_open()) {
		if (swd_halt(&link) || swd_reset(&link))
			pin_reset();
		else
			link.sleep_us(link.ctx, BOOT_US);
	} else
		pin_reset();
	ram_running = false;
	say("mcu: reset\n");
	session_close();
}

/* The backup: flash and info space read twice in chunks while halted,
 * kept only if the core stayed halted, the reads match and the image
 * area starts with a vector table. The boot loader's pages fault on a
 * read and are saved erased. */
static struct {
	struct adb_file *file;
	uint32_t off;
} backup;

static bool read_twice(uint32_t addr, uint32_t bytes, uint8_t *dst)
{
	if (swd_read_block(&link, addr, buf_a, bytes / 4) ||
	    swd_read_block(&link, addr, buf_b, bytes / 4)) {
		say("mcu: read failed at %08lx\n", addr);
		return false;
	}
	if (memcmp(buf_a, buf_b, bytes)) {
		say("mcu: refused: two reads at %08lx differ, the link is not reliable\n", addr);
		return false;
	}
	memcpy(dst, buf_a, bytes);
	return true;
}

static void backup_end(bool ok)
{
	if (!ok) {
		adb_fs_pin(backup.file, false);
		adb_fs_remove(backup.file);
		pinned = NULL;
		say("mcu: nothing saved\n");
	}
	restart();
	session_close();
}

static bool backup_save(void)
{
	static uint8_t info0[SWD_INFO0_SIZE];
	for (uint32_t off = 0; off < SWD_INFO0_SIZE; off += CHUNK)
		if (!read_twice(SWD_INFO0_BASE + off, CHUNK, info0 + off))
			return false;
	if (!swd_is_halted(&link)) {
		say("mcu: refused: the core ran during the reads\n");
		return false;
	}
	const char *why = swd_image_check(backup.file->data + SWD_FLASH_FIRST,
					  SWD_FLASH_SIZE - SWD_FLASH_FIRST, SWD_FLASH_FIRST);
	if (why) {
		say("mcu: refused: no plausible image at 0xc000 (%s)\n", why);
		return false;
	}
	uint32_t now = rtc_read(), crc_flash = crc32(0, backup.file->data, SWD_FLASH_SIZE),
		 crc_info0 = crc32(0, info0, sizeof info0);
	backup.file->size = SWD_FLASH_SIZE;
	backup.file->mtime = now;
	char manifest[128];
	int n = snprintf(manifest, sizeof manifest,
			 "mcu.flash 00000000 %lu %08lx\nmcu.info0 %08lx %lu %08lx\n",
			 (uint32_t)SWD_FLASH_SIZE, crc_flash, (uint32_t)SWD_INFO0_BASE,
			 (uint32_t)SWD_INFO0_SIZE, crc_info0);
	if (!adb_fs_write(INFO0_FILE, FILE_MODE, now, info0, sizeof info0) ||
	    !adb_fs_write(MANIFEST_FILE, FILE_MODE, now, manifest, (uint32_t)n)) {
		say("mcu: no room for %s and %s\n", INFO0_FILE, MANIFEST_FILE);
		return false;
	}
	say("%s", manifest);
	return true;
}

static bool backup_more(void)
{
	if (console_is_cancelled()) {
		say("mcu: backup stopped\n");
		backup_end(false);
		return false;
	}
	if (backup.off < SWD_FLASH_SIZE) {
		if (!read_twice(backup.off, CHUNK, backup.file->data + backup.off)) {
			backup_end(false);
			return false;
		}
		backup.off += CHUNK;
		if (!(backup.off % SHOW_EVERY))
			say("mcu: %lu / %lu\n", backup.off, (uint32_t)SWD_FLASH_SIZE);
		console_hurry();
		return true;
	}
	bool ok = backup_save();
	if (ok)
		say("mcu: saved %s, %s and %s for adb pull\n", FLASH_FILE, INFO0_FILE,
		    MANIFEST_FILE);
	backup_end(ok);
	return false;
}

/* The file is only made once the core is taken, so that a backup
 * that cannot start leaves an earlier one as it was. */
static void cmd_backup(void)
{
	if (!session_open())
		return;
	hold();
	if (!take()) {
		session_close();
		return;
	}
	struct adb_file *f = adb_fs_create(FLASH_FILE, FILE_MODE);
	if (!f || f->cap < SWD_FLASH_SIZE) {
		if (f)
			adb_fs_remove(f);
		say("mcu: no room for %s\n", FLASH_FILE);
		restart();
		session_close();
		return;
	}
	pin(f);
	backup.file = f;
	backup.off = SWD_FLASH_FIRST;
	memset(f->data, 0xff, SWD_FLASH_FIRST);
	console_continue(backup_more);
	console_hurry();
}

/* A flash a page per pass. ctrl-C stops it between pages with the core
 * parked; one whose output went away is let finish, as a stop leaves
 * the MCU without an image. */
static struct {
	struct swd_flash flash;
	uint32_t shown;
} flashing;

static void flash_failed(int r)
{
	if (swd_flash_abort(&flashing.flash))
		say("mcu: could not park the core: do not reset the MCU, flash again or restore\n");
	else if (r == SWD_ERR_STOPPED)
		say("mcu: stopped, the core is parked in SRAM: flash again or restore before any reset\n");
	else
		say("mcu: flash failed (%d), the boot loader is untouched: flash again or restore\n",
		    r);
	session_close();
}

static bool flash_more(void)
{
	if (console_is_cancelled()) {
		flash_failed(SWD_ERR_STOPPED);
		return false;
	}
	int ret = swd_flash_step(&flashing.flash);
	if (ret > 0) {
		uint32_t done = swd_flash_get_done(&flashing.flash);
		if (done - flashing.shown >= SHOW_EVERY) {
			flashing.shown = done;
			say("mcu: %lu / %lu\n", done, flashing.flash.size);
		}
		console_hurry();
		return true;
	}
	if (ret < 0) {
		flash_failed(ret);
		return false;
	}
	parked = false;
	say("mcu: flashed %lu bytes at %08lx, crc32 %08lx\n", flashing.flash.size,
	    flashing.flash.addr, crc32(0, flashing.flash.img, flashing.flash.size));
	restart();
	session_close();
	return false;
}

static void start_flash(const char *name, bool restore)
{
	struct adb_file *f = adb_fs_find(name);
	if (!f) {
		say("mcu: no %s: adb push it first\n", name);
		return;
	}
	const uint8_t *img = f->data;
	uint32_t size = f->size;
	const char *why = NULL;
	if (restore) {
		if (size != SWD_FLASH_SIZE)
			why = "not a flash backup";
		img += SWD_FLASH_FIRST;
		size -= SWD_FLASH_FIRST;
	} else if (size > SWD_IMAGE_END - SWD_FLASH_FIRST)
		why = "image runs into the settings at 0xe8000";
	if (!why)
		why = swd_flash_check(SWD_FLASH_FIRST, size);
	if (!why)
		why = swd_image_check(img, size, SWD_FLASH_FIRST);
	if (why) {
		say("mcu: refused: %s\n", why);
		return;
	}
	if (!pin(f) || !session_open())
		return;
	hold();
	if (!take()) {
		session_close();
		return;
	}
	int ret = swd_flash_begin(&flashing.flash, &link, SWD_FLASH_FIRST, img, size);
	if (ret && flashing.flash.phase == SWD_FLASH_UNTOUCHED) {
		say("mcu: flash failed (%d), nothing written\n", ret);
		restart();
		session_close();
		return;
	}
	parked = true;
	if (ret) {
		flash_failed(ret);
		return;
	}
	flashing.shown = 0;
	say("mcu: flashing %lu bytes from %s\n", size, name);
	console_continue(flash_more);
	console_hurry();
}

static void cmd_ramrun(const char *args)
{
	uint32_t addr;
	if (!parse_u32(&args, &addr)) {
		say("usage: mcu ramrun <addr> [file]\n");
		return;
	}
	const char *name = word_arg(args, RAM_FILE);
	struct adb_file *f = adb_fs_find(name);
	if (!f) {
		say("mcu: no %s: adb push it first\n", name);
		return;
	}
	const char *why = swd_ram_check(addr, f->size);
	if (!why)
		why = swd_image_check(f->data, f->size, addr);
	if (why) {
		say("mcu: refused: %s\n", why);
		return;
	}
	if (!pin(f) || !session_open())
		return;
	hold();
	if (take()) {
		int ret = swd_ram_run(&link, f->data, f->size, addr);
		if (ret) {
			say("mcu: ramrun failed (%d)\n", ret);
			restart();
		} else {
			ram_running = true;
			say("mcu: running from %08lx until mcu reset\n", addr);
		}
	}
	session_close();
}

/* The log, from the box's log region; followed, the new part of the
 * ring every FOLLOW_MS. */
static struct {
	struct swd_box box;
	uint32_t pos, next;
} log_view;

static bool log_open(void)
{
	if (!session_open())
		return false;
	const char *why = debug_on() ? swd_box_read(&link, &log_view.box) : "";
	if (why && *why)
		say("mcu: %s (magic %08lx)\n", why, log_view.box.magic);
	if (why) {
		session_close();
		return false;
	}
	return true;
}

static bool log_dump(bool record)
{
	static uint32_t zone[SWD_LOG_MAX / 4];
	const char *why = swd_box_log(&link, &log_view.box, record, zone, to_console, NULL);
	if (why)
		say("mcu: %s\n", why);
	return !why;
}

static bool log_ring(uint32_t from, uint32_t n, uint32_t cap)
{
	while (n) {
		uint32_t seg = n < cap - from ? n : cap - from;
		if (seg > CHUNK - 8)
			seg = CHUNK - 8;
		uint32_t at = log_view.box.log_base + 12 + from, lo = at & ~3u,
			 words = (at + seg - lo + 3) / 4;
		if (swd_read_block(&link, lo, buf_a, words))
			return false;
		console_write((const char *)buf_a + (at - lo), seg);
		from = (from + seg) % cap;
		n -= seg;
	}
	return true;
}

static bool log_follow(void)
{
	if (console_is_cancelled() || !console_is_connected()) {
		session_close();
		return false;
	}
	uint32_t now = time_ms();
	if ((int32_t)(now - log_view.next) < 0 || console_get_room() < 256)
		return true;
	log_view.next = now + FOLLOW_MS;
	uint32_t h[3], cap = log_view.box.log_console - 12;
	if (swd_read_block(&link, log_view.box.log_base, h, 3)) {
		say("mcu: read failed\n");
		session_close();
		return false;
	}
	if (h[0] != SWD_LOG_SIG || h[1] >= cap)
		return true;
	uint32_t len = (h[1] + cap - log_view.pos) % cap, room = (uint32_t)console_get_room();
	if (len > room)
		len = room;
	if (!log_ring(log_view.pos, len, cap)) {
		say("mcu: read failed\n");
		session_close();
		return false;
	}
	log_view.pos = (log_view.pos + len) % cap;
	return true;
}

static void cmd_log(const char *args)
{
	bool follow = !strcmp(args, "-f");
	if (*args && !follow) {
		say("usage: mcu log [-f]\n");
		return;
	}
	if (!log_open())
		return;
	if (!follow) {
		if (log_dump(false)) {
			say("\n--- fault record:\n");
			log_dump(true);
		}
		session_close();
		return;
	}
	if (!log_dump(false) || swd_read(&link, log_view.box.log_base + 4, &log_view.pos)) {
		session_close();
		return;
	}
	if (log_view.pos >= log_view.box.log_console - 12) {
		say("mcu: the log's write position %lu is past its end\n", log_view.pos);
		session_close();
		return;
	}
	log_view.next = time_ms();
	console_continue(log_follow);
}

/* The external NOR flash, read by the firmware a chunk at a time into
 * its SRAM while the core runs, never halted. Each pass does at most
 * one chunk's read over SWD, so the hub driver keeps the link going.
 * The box has no request that writes or erases the NOR. */
static struct {
	struct adb_file *file;
	uint32_t off, len, done, asked, addr;
	bool fetched;
} nor_dump;

static void nor_end(bool saved)
{
	swd_box_nor_stop(&link);
	if (saved) {
		nor_dump.file->size = nor_dump.len;
		nor_dump.file->mtime = rtc_read();
		say("mcu: saved %s, %lu bytes from %08lx, crc32 %08lx, for adb pull\n", NOR_FILE,
		    nor_dump.len, nor_dump.off, crc32(0, nor_dump.file->data, nor_dump.len));
	} else {
		adb_fs_pin(nor_dump.file, false);
		adb_fs_remove(nor_dump.file);
		pinned = NULL;
		say("mcu: nothing saved\n");
	}
	session_close();
}

static bool nor_ask(void)
{
	if (swd_box_nor_ask(&link, nor_dump.off + nor_dump.done))
		return false;
	nor_dump.asked = time_ms();
	nor_dump.fetched = false;
	return true;
}

static const char *nor_step(void)
{
	if (!nor_dump.fetched) {
		int ret = swd_box_nor_answer(&link, nor_dump.off + nor_dump.done, &nor_dump.addr);
		if (ret == 1)
			return time_ms() - nor_dump.asked > NOR_WAIT_MS ?
				       "no answer: flash a firmware that reads the NOR" :
				       NULL;
		if (ret == SWD_ERR_REFUSED)
			return "the MCU could not read it, past its end or no NOR";
		if (ret || swd_read_block(&link, nor_dump.addr, buf_a, SWD_NOR_CHUNK / 4))
			return "no link to the MCU";
		nor_dump.fetched = true;
		return NULL;
	}
	if (swd_read_block(&link, nor_dump.addr, buf_b, SWD_NOR_CHUNK / 4))
		return "no link to the MCU";
	if (memcmp(buf_a, buf_b, SWD_NOR_CHUNK))
		return "two reads differ, the link is not reliable";
	memcpy(nor_dump.file->data + nor_dump.done, buf_a, SWD_NOR_CHUNK);
	nor_dump.done += SWD_NOR_CHUNK;
	if (nor_dump.done < nor_dump.len && !nor_ask())
		return "no link to the MCU";
	return NULL;
}

static bool nor_more(void)
{
	if (console_is_cancelled()) {
		say("mcu: stopped\n");
		nor_end(false);
		return false;
	}
	uint32_t done = nor_dump.done;
	const char *why = nor_step();
	if (why) {
		say("mcu: NOR at %08lx: %s\n", nor_dump.off + nor_dump.done, why);
		nor_end(false);
		return false;
	}
	if (nor_dump.done < nor_dump.len) {
		if (nor_dump.done != done && !(nor_dump.done % SHOW_EVERY))
			say("mcu: %lu / %lu\n", nor_dump.done, nor_dump.len);
		console_hurry();
		return true;
	}
	nor_end(true);
	return false;
}

static void cmd_nor(const char *args)
{
	uint32_t off = 0, len = ADB_BIG_MAX;
	if ((*args && !parse_u32(&args, &off)) || (*args && !parse_u32(&args, &len)) || *args ||
	    !len || len > ADB_BIG_MAX || (off | len) % SWD_NOR_CHUNK || off > SWD_NOR_END - len) {
		say("usage: mcu nor [offset] [bytes], multiples of %u, at most %u bytes\n",
		    SWD_NOR_CHUNK, ADB_BIG_MAX);
		return;
	}
	if (!log_open())
		return;
	struct adb_file *file = adb_fs_create(NOR_FILE, FILE_MODE);
	if (!file || file->cap < len) {
		if (file)
			adb_fs_remove(file);
		say("mcu: no room for %s\n", NOR_FILE);
		session_close();
		return;
	}
	pin(file);
	nor_dump.file = file;
	nor_dump.off = off;
	nor_dump.len = len;
	nor_dump.done = 0;
	if (!nor_ask()) {
		say("mcu: no link to the MCU\n");
		nor_end(false);
		return;
	}
	say("mcu: reading %lu bytes of the NOR from %08lx\n", len, off);
	console_continue(nor_more);
	console_hurry();
}

/* The firmware's console: what is typed is stored where it arrives and
 * passed on a byte at a time from the main loop. What was typed before
 * ctrl-] still goes, for as long as the firmware takes it within
 * LEAVE_MS. */
static struct {
	char input[SHELL_IN];
	volatile uint32_t head, tail;
	uint32_t next, leave_t;
	bool leaving;
} shell;

static void shell_in(const char *buf, size_t n)
{
	if (shell.leaving)
		return;
	for (size_t i = 0; i < n; i++) {
		uint32_t next = (shell.head + 1) % SHELL_IN;
		if (next == shell.tail)
			return;
		shell.input[shell.head] = buf[i];
		shell.head = next;
	}
}

/* The firmware's console ends lines with CRLF, ours adds the CR. */
static void shell_out(const char *s, size_t n, void *ctx)
{
	if (n && *s != '\r')
		console_write(s, n);
}

static void shell_end(const char *why)
{
	swd_box_attach(&link, false);
	if (why)
		say("mcu: %s\n", why);
	session_close();
}

static bool shell_more(void)
{
	if (!console_is_connected()) {
		shell_end(NULL);
		return false;
	}
	uint32_t now = time_ms();
	if (console_is_cancelled() && !shell.leaving) {
		shell.leaving = true;
		shell.leave_t = now;
		shell.next = now - SHELL_MS;
	}
	if (shell.leaving)
		console_hurry();
	if (now - shell.next < SHELL_MS)
		return true;
	shell.next = now;
	while (shell.tail != shell.head) {
		int e = swd_box_put(&link, (uint8_t)shell.input[shell.tail]);
		if (e < 0) {
			shell_end("no link to the MCU");
			return false;
		}
		if (e)
			break;
		shell.tail = (shell.tail + 1) % SHELL_IN;
	}
	if (swd_box_drain(&link, shell_out, NULL)) {
		shell_end("no link to the MCU");
		return false;
	}
	if (shell.leaving && (shell.tail == shell.head || now - shell.leave_t >= LEAVE_MS)) {
		shell_end(NULL);
		return false;
	}
	return true;
}

static void cmd_shell(void)
{
	if (!log_open())
		return;
	if (swd_box_attach(&link, true)) {
		shell_end("no link to the MCU");
		return;
	}
	shell.head = shell.tail = 0;
	shell.leaving = false;
	shell.next = time_ms();
	say("mcu: console, ctrl-] to leave\n");
	console_passthrough(shell_in);
	console_continue(shell_more);
}

/* Short sessions from the hub driver, with a short wait, so an MCU that
 * does not answer delays it by little. */
static bool swd_free(void)
{
	return mcu_swd_available() && !open && !held && !snshub_is_held();
}

static int quick_open(void)
{
	debug_port.wait_us = CAPTURE_US;
	int ret = swd_dp_connect(&debug_port, swd_phy_open(PINS.swdclk, PINS.swdio));
	swd_dp_link(&debug_port, &link);
	uint32_t id = 0;
	if (!ret)
		ret = swd_read(&link, CPUID, &id);
	if (!ret && (id & 0xfffffff0u) != CPUID_M4)
		ret = SWD_DP_LINK;
	if (ret) {
		swd_dp_disconnect(&debug_port);
		swd_phy_close();
	}
	return ret;
}

static void quick_close(void)
{
	swd_end(&link);
	swd_phy_close();
}

static bool capture(const char *why)
{
	static char text[MCU_BB_TEXT_MAX];
	char line[160];
	int n = mcu_bb_capture(&link, why, captures, text, sizeof text, line, sizeof line);
	log_printf("%s\n", line);
	if (n < 0)
		return false;
	if (!adb_fs_write(mcu_bb_name(captures), FILE_MODE, rtc_read(), text, (uint32_t)n))
		log_printf("mcu: no room for %s\n", mcu_bb_name(captures));
	captures++;
	return true;
}

/* The core runs again once the session ends, before the reset. */
bool mcu_save_blackbox(const char *why)
{
	if (!swd_free())
		return false;
	int ret = quick_open();
	if (ret) {
		log_printf("mcu: %s, no SWD link (%d)\n", why, ret);
		return false;
	}
	bool ok = capture(why);
	quick_close();
	return ok;
}

/* The MCU clears the box when it starts, so this follows each start. */
static bool watching;
static uint32_t fault_seen;

void mcu_watch(void)
{
	struct swd_box b;
	watching = false;
	if (!swd_free())
		return;
	int ret = quick_open();
	if (!ret) {
		ret = swd_box_read(&link, &b) ?
			      SWD_ERR_REFUSED :
			      swd_write(&link, SWD_BOX_BASE + SWD_BOX_AP_WATCH, SWD_BOX_WATCHING);
		quick_close();
	}
	if (ret)
		log_printf("mcu: not watching for faults (%d)\n", ret);
	watching = !ret;
	fault_seen = 0;
}

void mcu_unwatch(void)
{
	watching = false;
}

/* Each bad read while up_int stays high comes here again, so a fault is
 * only taken once. The MCU resets itself once it has the ack. */
bool mcu_fault_check(void)
{
	struct swd_box b;
	uint32_t seq = 0;
	if (!watching || !swd_free() || quick_open())
		return false;
	bool fault = !swd_box_read(&link, &b) &&
		     !swd_read(&link, SWD_BOX_BASE + SWD_BOX_FAULT_SEQ, &seq) && seq &&
		     seq != fault_seen;
	if (fault) {
		fault_seen = seq;
		capture("fault");
		if (swd_write(&link, SWD_BOX_BASE + SWD_BOX_FAULT_ACK, seq))
			log_printf("mcu: fault not acknowledged\n");
		watching = false;
	}
	quick_close();
	return fault;
}

void mcu_command(const char *args, say_fn s)
{
	say = s;
	const char *rest = args;
	while (*rest && *rest != ' ')
		rest++;
	size_t n = (size_t)(rest - args);
	while (*rest == ' ')
		rest++;
#define IS(w) (n == sizeof(w) - 1 && !strncmp(args, w, n))
	if (IS("probe"))
		cmd_probe();
	else if (IS("status"))
		cmd_status();
	else if (IS("khz"))
		cmd_khz(rest);
	else if (IS("backup") && !*rest)
		cmd_backup();
	else if (IS("flash"))
		start_flash(word_arg(rest, IMAGE_FILE), false);
	else if (IS("restore"))
		start_flash(word_arg(rest, FLASH_FILE), true);
	else if (IS("ramrun"))
		cmd_ramrun(rest);
	else if (IS("log"))
		cmd_log(rest);
	else if (IS("shell") && !*rest)
		cmd_shell();
	else if (IS("reset") && !*rest)
		cmd_reset();
	else if (IS("peek"))
		cmd_peek(rest);
	else if (IS("regs") && !*rest)
		cmd_regs();
	else if (IS("nor"))
		cmd_nor(rest);
	else
		say("usage: mcu %s\n", MCU_USAGE);
#undef IS
}
