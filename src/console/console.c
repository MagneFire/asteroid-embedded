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

#ifdef SOC_RESET_WATCH
static void cmd_reset(const char *args)
{
	console_say("reset: wiping the store and rebooting\n");
	console_say("reset: failed (%d)\n", action_reset_watch());
}
#endif

#ifndef SOC_NO_EMMC
static void hexdump(uint32_t base, const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i += 16) {
		char hex[16 * 3 + 1], asc[17];
		for (uint32_t j = 0; j < 16; j++) {
			uint8_t c = i + j < n ? p[i + j] : 0;
			snprintf(hex + j * 3, 4, i + j < n ? " %02x" : "   ", c);
			asc[j] = i + j < n ? (c >= 0x20 && c < 0x7f ? (char)c : '.') : ' ';
		}
		asc[16] = 0;
		console_say("%08lx:%s  %s\n", base + i, hex, asc);
	}
}

static uint32_t bits(const uint32_t *r, unsigned start, unsigned len)
{
	uint32_t v = 0;
	for (unsigned i = 0; i < len; i++)
		v |= ((r[(start + i) / 32] >> ((start + i) % 32)) & 1u) << i;
	return v;
}

static void cmd_emmc(const char *args)
{
	int r = emmc_init(strcmp(args, "safe") != 0);
	const struct emmc_info *c = emmc_card();
	console_say("host: mci %08lx caps %08lx, %u-bit, %lu Hz%s\n", c->mci_version, c->caps,
		    c->bus_width, c->clock_hz, c->high_speed ? ", HS" : "");
	if (r) {
		console_say("init failed: %d (log has details)\n", r);
		return;
	}
	char pnm[7];
	for (int i = 0; i < 6; i++)
		pnm[i] = (char)bits(c->cid, 96 - i * 8, 8);
	pnm[6] = 0;
	const uint8_t *e = c->ext_csd;
	console_say("cid: mid %02lx oid %02lx name %s rev %lu.%lu serial %08lx date %lu/%lu\n",
		    bits(c->cid, 120, 8), bits(c->cid, 104, 8), pnm, bits(c->cid, 52, 4),
		    bits(c->cid, 48, 4), bits(c->cid, 16, 32), bits(c->cid, 12, 4),
		    bits(c->cid, 8, 4));
	console_say("csd: structure %lu spec %lu tran_speed %02lx\n", bits(c->csd, 126, 2),
		    bits(c->csd, 122, 4), bits(c->csd, 96, 8));
	console_say("ocr %08lx, %lu sectors = %lu MiB\n", c->ocr, c->sectors, c->sectors / 2048);
	console_say("ext_csd: rev %u card_type %02x hs_timing %u bus_width %u part_config %02x\n",
		    e[192], e[196], e[185], e[183], e[179]);
	console_say(
		"ext_csd: boot %u x 128 KiB, rpmb %u x 128 KiB, rst_n %u, wr_rel %02x/%02x, erase_grp_def %u\n",
		e[226], e[168], e[162], e[166], e[167], e[175]);
	console_say("ext_csd: pre_eol %u life %u/%u, fw %02x%02x%02x%02x%02x%02x%02x%02x\n", e[267],
		    e[268], e[269], e[254], e[255], e[256], e[257], e[258], e[259], e[260], e[261]);
}

static bool storage_ready(void)
{
	const struct emmc_info *c = emmc_card();
	int r = 0;
	if (!c->ready && (r = emmc_init(true))) {
		console_say("emmc init failed: %d\n", r);
		return false;
	}
	if (!emmc_part_count() && (r = emmc_part_scan())) {
		console_say("no usable GPT: %d\n", r);
		return false;
	}
	return true;
}

static void cmd_part(const char *args)
{
	if (!storage_ready())
		return;
	for (unsigned i = 0; i < emmc_part_count(); i++) {
		const struct emmc_part *p = emmc_part_get(i);
		console_say("%2u %-12s %8lu %8lu %7lu KiB\n", i + 1, p->name, p->first, p->count,
			    p->count / 2);
	}
}

static void cmd_emmcrd(const char *args)
{
	char name[37];
	unsigned n = 0;
	args = console_skip_spaces(args);
	while (*args && *args != ' ' && *args != '\t' && n < sizeof name - 1)
		name[n++] = *args++;
	name[n] = 0;
	uint32_t off, count = 1, first, size;
	if (!n || !console_parse_num(&args, 0, &off) ||
	    (*console_skip_spaces(args) && !console_parse_num(&args, 0, &count)) || !count ||
	    count > 8) {
		console_say("usage: emmcrd <partition> <sector> [count 1-8]\n");
		return;
	}
	if (!storage_ready())
		return;
	if (emmc_part_find(name, &first, &size)) {
		console_say("no partition %s\n", name);
		return;
	}
	if (off >= size || count > size - off) {
		console_say("outside %s (%lu sectors)\n", name, size);
		return;
	}
	static uint8_t buf[8 * EMMC_BLOCK];
	int r = emmc_read(first + off, count, buf);
	if (r) {
		console_say("read failed: %d\n", r);
		return;
	}
	hexdump(off * EMMC_BLOCK, buf, count * EMMC_BLOCK);
}

static void ls_fn(const char *name, unsigned len, uint32_t ino, unsigned type, void *ctx)
{
	static const char types[] = "?-dcbpsl";
	console_say("%c %8lu %s\n", type < 8 ? types[type] : '?', ino, name);
}
#endif

static struct ext4 *lookup(const char *args, struct ext4_inode *in)
{
	const char *rest;
	struct ext4 *fs = storage_resolve(console_skip_spaces(args), &rest);
	if (!fs) {
		console_say("storage not mounted (see log)\n");
		return NULL;
	}
	int r = ext4_lookup(fs, rest, in);
	if (r) {
		console_say("%s: %s\n", rest, ext4_strerror(r));
		return NULL;
	}
	return fs;
}

#ifndef SOC_NO_EMMC
static void cmd_ls(const char *args)
{
	struct ext4_inode in;
	struct ext4 *fs = lookup(args, &in);
	if (!fs)
		return;
	if ((in.mode & EXT4_S_IFMT) != EXT4_S_IFDIR) {
		console_say("mode %04x, %lu bytes, flags %08lx, inode %lu\n", in.mode,
			    (uint32_t)in.size, in.flags, in.ino);
		return;
	}
	int r = ext4_list(fs, &in, ls_fn, NULL);
	if (r)
		console_say("%s\n", ext4_strerror(r));
}

static void cmd_cat(const char *args)
{
	struct ext4_inode in;
	struct ext4 *fs = lookup(args, &in);
	if (!fs)
		return;
	static char buf[2048];
	int r = ext4_read(fs, &in, 0, buf, sizeof buf - 1);
	if (r < 0) {
		console_say("%s\n", ext4_strerror(r));
		return;
	}
	for (int i = 0; i < r; i++)
		if ((buf[i] < 0x20 || buf[i] >= 0x7f) && buf[i] != '\n' && buf[i] != '\t')
			buf[i] = '.';
	buf[r] = 0;
	for (int i = 0; i < r; i += 160)
		console_say("%.160s", buf + i);
	if (r && buf[r - 1] != '\n')
		console_say("\n");
	if (in.size > (uint64_t)r)
		console_say("[%lu of %lu bytes]\n", (uint32_t)r, (uint32_t)in.size);
}

static void cmd_fs(const char *args)
{
	if (storage_mount()) {
		console_say("storage not mounted (see log)\n");
		return;
	}
	struct ext4 *v[2] = { storage_userdata(), storage_rootfs() };
	for (int i = 0; i < 2; i++) {
		if (i && v[1] == v[0])
			break;
		struct ext4 *fs = v[i];
		console_say(
			"%s: label '%s' bs %lu blocks %lu inodes %lu isize %lu desc %lu state %04x\n",
			fs->name, fs->label, fs->bs, (uint32_t)fs->blocks, fs->inodes,
			fs->inode_size, fs->desc_size, fs->state);
		console_say("  compat %08lx incompat %08lx ro_compat %08lx mount_opts %08lx%s\n",
			    fs->compat, fs->incompat, fs->ro_compat, fs->default_mount_opts,
			    (fs->incompat & EXT4_INCOMPAT_RECOVER) ? " NEEDS RECOVERY" : "");
	}
	console_say("AsteroidOS root: %s\n", storage_rootfs_where());
}
#endif

static void cmd_store(const char *args)
{
	int r = store_open();
	const struct store_info *s = store_info();
	if (r) {
		console_say("no store (%s): %s\n", STORE_PARTITION,
			    s->why ? s->why : "storage not mounted");
		return;
	}
	console_say("%lu bytes, %s%s\n", s->size,
		    s->writable ? "writable" : "read-only: ", s->why ? s->why : "");
	for (unsigned i = 0; i < s->nsegs; i++)
		console_say("  offset %7lu: lba %8lu + %lu\n", s->segs[i].off, s->segs[i].lba,
			    s->segs[i].count);
}

#ifndef SOC_NO_EMMC
static void cmd_emmctest(const char *args)
{
	if (store_open() || !store_info()->writable) {
		console_say("store not writable\n");
		return;
	}
	static uint8_t save[4096], pat[4096], back[4096];
	uint32_t off = store_info()->size - sizeof save;
	int r = store_read(off, save, sizeof save);
	for (uint32_t i = 0; i < sizeof pat; i++)
		pat[i] = (uint8_t)(i * 7 + time_us());
	uint32_t t0 = time_us();
	if (!r)
		r = store_write(off, pat, sizeof pat);
	uint32_t t1 = time_us();
	if (!r)
		r = store_read(off, back, sizeof back);
	bool same = !r && !memcmp(pat, back, sizeof pat);
	int r2 = store_write(off, save, sizeof save);
	if (!r2)
		r2 = store_read(off, back, sizeof back);
	bool restored = !r2 && !memcmp(save, back, sizeof save);
	console_say("write %d (%lu us), compare %s, restore %s\n", r, t1 - t0,
		    same ? "ok" : "FAILED", restored ? "ok" : "FAILED");
}
#endif

static void kv_fn(const char *key, const uint8_t *val, unsigned len, void *ctx)
{
	console_say("%s (%u bytes):", key, len);
	for (unsigned i = 0; i < len && i < 32; i++)
		console_say(" %02x", val[i]);
	console_say(len > 32 ? " ...\n" : "\n");
}

static void cmd_kv(const char *args)
{
	char op[8], key[KV_KEY_MAX + 1];
	unsigned n = 0;
	args = console_skip_spaces(args);
	while (*args && *args != ' ' && n < sizeof op - 1)
		op[n++] = *args++;
	op[n] = 0;
	args = console_skip_spaces(args);
	n = 0;
	while (*args && *args != ' ' && n < sizeof key - 1)
		key[n++] = *args++;
	key[n] = 0;
	args = console_skip_spaces(args);
	int r;
	if (!*op) {
		r = kv_each(kv_fn, NULL);
		if (!r)
			console_say("seq %lu\n", kv_seq());
	} else if (!strcmp(op, "set") && *key) {
		r = kv_set(key, args, (unsigned)strlen(args));
	} else if (!strcmp(op, "del") && *key) {
		r = kv_del(key);
	} else {
		console_say("usage: kv [set <key> <text> | del <key>]\n");
		return;
	}
	if (r)
		console_say("kv: %d\n", r);
}

struct btscan {
	struct ext4 *fs;
	char dir[96];
};

static void bt_peer_fn(const char *name, unsigned len, uint32_t ino, unsigned type, void *ctx)
{
	struct btscan *b = ctx;
	if (len != 17 || name[2] != ':')
		return;
	char path[128];
	snprintf(path, sizeof path, "%s/%s/info", b->dir, name);
	struct ext4_inode in;
	static char info[1536];
	if (ext4_lookup(b->fs, path, &in)) {
		console_say("  %s: no info\n", name);
		return;
	}
	int r = ext4_read(b->fs, &in, 0, info, sizeof info - 1);
	if (r < 0)
		return;
	info[r] = 0;
	static const char *groups[] = { "[LongTermKey]",
					"[PeripheralLongTermKey]",
					"[SlaveLongTermKey]",
					"[IdentityResolvingKey]",
					"[LocalSignatureKey]",
					"[RemoteSignatureKey]",
					"[LinkKey]" };
	console_say("  %s:", name);
	for (unsigned i = 0; i < ARRAY_SIZE(groups); i++) {
		size_t gl = strlen(groups[i]);
		for (const char *p = info; *p; p++)
			if (!strncmp(p, groups[i], gl)) {
				char g[32];
				memcpy(g, groups[i] + 1, gl - 2);
				g[gl - 2] = 0;
				console_say(" %s", g);
				break;
			}
	}
	const char *t = info;
	while (*t && strncmp(t, "AddressType=", 12))
		t++;
	if (*t) {
		char a[24];
		unsigned k = 0;
		while (t[k] && t[k] != '\n' && k < sizeof a - 1) {
			a[k] = t[k];
			k++;
		}
		a[k] = 0;
		console_say(" %s", a);
	}
	console_say("\n");
}

static void bt_adapter_fn(const char *name, unsigned len, uint32_t ino, unsigned type, void *ctx)
{
	struct btscan *b = ctx;
	if (len != 17 || name[2] != ':')
		return;
	struct btscan peers = { b->fs, "" };
	snprintf(peers.dir, sizeof peers.dir, "/var/lib/bluetooth/%s", name);
	console_say("adapter %s\n", name);
	struct ext4_inode in;
	if (!ext4_lookup(b->fs, peers.dir, &in))
		ext4_list(b->fs, &in, bt_peer_fn, &peers);
}

static void cmd_btinfo(const char *args)
{
	struct ext4_inode in;
	struct ext4 *fs = lookup("/var/lib/bluetooth-rfkill-event/bluetooth_address", &in);
	if (fs) {
		char addr[24] = { 0 };
		int r = ext4_read(fs, &in, 0, addr, 17);
		console_say("bluetooth_address: %s\n", r == 17 ? addr : "unreadable");
	}
	fs = lookup("/var/lib/bluetooth", &in);
	if (!fs)
		return;
	struct btscan b = { fs, "" };
	ext4_list(fs, &in, bt_adapter_fn, &b);
}

static void cmd_touch(const char *args)
{
	uint32_t v[5] = { 0, 0, 0, 0, 0 };
	bool swipe = !strncmp(args, "swipe ", 6), tap = !strncmp(args, "tap ", 4);
	const char *p = args + (swipe ? 6 : 4);
	unsigned need = swipe ? 4 : 2, n = 0;
	while (n < need + (swipe ? 1 : 0)) {
		while (*p == ' ')
			p++;
		if (!*p || !console_parse_num(&p, 10, &v[n]))
			break;
		n++;
	}
	if ((!swipe && !tap) || n < need) {
		console_say("usage: touch tap <x> <y> | swipe <x0> <y0> <x1> <y1> [ms]\n");
		return;
	}
	if (tap)
		touch_inject((int)v[0], (int)v[1], (int)v[0], (int)v[1], 60);
	else
		touch_inject((int)v[0], (int)v[1], (int)v[2], (int)v[3], n > 4 ? v[4] : 200);
	console_say("touch %s\n", swipe ? "swipe" : "tap");
}

static void cmd_prof(const char *args)
{
	uint32_t n;
	if (*args && console_parse_num(&args, 10, &n)) {
		prof_start(n);
		console_say("prof: taking %lu samples\n", n);
	} else
		prof_report(console_say);
}

static void cmd_frames(const char *args)
{
	uint32_t n;
	if (*args && console_parse_num(&args, 10, &n)) {
		frame_trace_start(n);
		console_say("frames: tracing %lu\n", n);
	} else
		frame_trace_report(console_say);
}

static void cmd_shot(const char *args)
{
	uint32_t n = 0;
	if (strncmp(args, "layer", 5)) {
		screenshot_to_file(-1);
	} else {
		args += 5;
		while (*args == ' ')
			args++;
		if (*args && (!console_parse_num(&args, 10, &n) || n >= UI_PANELS)) {
			console_say("usage: shot [layer [0-%u]]\n", UI_PANELS - 1);
			return;
		}
		screenshot_to_file((int)n);
	}
	console_say("encoding, then adb pull screen.jpg\n");
}

static void cmd_hub(const char *args)
{
	uint8_t buf[36];
	unsigned n = 0;
	if (!strcmp(args, "timepiece")) {
		if (!hub_has_timepiece()) {
			console_say("hub: no timepiece on this watch\n");
			return;
		}
		action_setting_toggled(UI_TIMEPIECE);
		console_say("hub: timepiece refused, staying on\n");
		return;
	}
	if (!strcmp(args, "pressure")) {
		int32_t p = 0;
		bool got = false;
		if (hub_pressure_start())
			for (int i = 0; i < 20 && !(got = hub_pressure(&p)); i++)
				delay_ms(10);
		if (got)
			console_say("hub: pressure %ld.%02ld hPa\n", (long)(p / 4096),
				    (long)(p % 4096 * 100 / 4096));
		else
			console_say("hub: no pressure reading\n");
		return;
	}
	if (!strncmp(args, "mode ", 5)) {
		const char *p = args + 5;
		uint32_t code = 0;
		console_parse_num(&p, 10, &code);
		console_say("hub: mode %lu: %s\n", code,
			    hub_mode(code) ? "refused (1 band, 2 ambient, 3 normal)" : "sent");
		return;
	}
	if (!strncmp(args, "turnaround ", 11)) {
		const char *p = args + 11;
		uint32_t us;
		if (!console_parse_num(&p, 10, &us) || us > 10000) {
			console_say("usage: hub turnaround <0-10000 us>\n");
			return;
		}
		console_say("hub: turnaround %lu us: %s\n", us,
			    hub_option("turnaround", us) ? "not on this watch" : "set");
		return;
	}
	if (!strncmp(args, "smd ", 4)) {
		const char *m = args + 4;
		uint32_t v = !strcmp(m, "off")   ? 0 :
			     !strcmp(m, "short") ? 2 :
			     !strcmp(m, "long")  ? 3 :
						   1;
		int r = v == 1 ? 0 : hub_option("smd", v);
		if (v == 1)
			console_say("usage: hub smd off|short|long\n");
		else
			console_say("hub: significant motion %s: %s\n", m,
				    r == -2 ? "not taken by the chip, trying again" :
				    r       ? "not on this watch" :
					      "set");
		return;
	}
	if (!strncmp(args, "steps ", 6)) {
		const char *p = args + 6;
		uint32_t mg = 0;
		if (!strcmp(p, "lp") || !strcmp(p, "normal")) {
			bool lp = !strcmp(p, "lp");
			console_say("hub: steps in %s mode: %s\n", lp ? "low power" : "normal",
				    hub_option("steps_lp", lp) ? "not on this watch" : "set");
			return;
		}
		if (!strncmp(p, "threshold ", 10)) {
			p += 10;
			if (console_parse_num(&p, 10, &mg) && mg >= 10 && mg <= 1000) {
				console_say("hub: steps threshold %lu mg: %s\n", mg,
					    hub_option("steps_threshold", mg) ?
						    "not on this watch" :
						    "set");
				return;
			}
		}
		if (!strncmp(p, "wm ", 3)) {
			p += 3;
			uint32_t bytes = 0;
			if (console_parse_num(&p, 10, &bytes)) {
				console_say("hub: steps watermark %lu bytes: %s\n", bytes,
					    hub_option("steps_wm", bytes) ? "not taken" : "set");
				return;
			}
		}
		console_say("usage: hub steps lp|normal|threshold <10-1000 mg>|wm <bytes>\n");
		return;
	}
	if (!strncmp(args, "mask ", 5)) {
		bool on = !strcmp(args + 5, "on");
		if (!on && strcmp(args + 5, "off")) {
			console_say("usage: hub mask on|off\n");
			return;
		}
		console_say("hub: masking %s: %s\n", on ? "on" : "off",
			    hub_option("mask", on) ? "not on this watch" : "set");
		return;
	}
	if (strncmp(args, "send ", 5)) {
		hub_status(console_say);
		return;
	}
	args += 5;
	for (uint32_t v; n < sizeof buf && console_parse_num(&args, 16, &v) && v < 256; n++)
		buf[n] = (uint8_t)v;
	console_say("hub: send %u bytes: %d\n", n, hub_send(buf, n));
}

/* The M4 hub's registers, as the vendor's raw_i2c: bank, offset and
 * bytes in hex. */
static void cmd_m4(const char *args)
{
	uint32_t bank, offset, v;
	uint8_t w[4], r[32];
	unsigned n = 0;
	if (!strncmp(args, "pm ", 3)) {
		args += 3;
		if (!console_parse_num(&args, 10, &v) || v > 1) {
			console_say("usage: m4 pm 0|1\n");
			return;
		}
		console_say("m4: power management %s: %d\n", v ? "on" : "off",
			    hub_power_management(v));
		return;
	}
	bool rd = !strncmp(args, "rd ", 3), wr = !strncmp(args, "wr ", 3);
	if ((!rd && !wr) || (args += 3, !console_parse_num(&args, 16, &bank)) || bank > 255 ||
	    !console_parse_num(&args, 16, &offset) || offset > 255) {
		console_say(
			"usage: m4 rd <bank> <offset> <bytes> | wr <bank> <offset> <byte>... | pm 0|1 (hex)\n");
		return;
	}
	if (rd) {
		if (!console_parse_num(&args, 16, &v) || v < 1 || v > sizeof r) {
			console_say("m4: 1 to %u bytes\n", (unsigned)sizeof r);
			return;
		}
		int ret = hub_raw((uint8_t)bank, (uint8_t)offset, NULL, 0, r, v);
		console_say("m4: read %02lx %02lx: %d", bank, offset, ret);
		for (unsigned i = 0; !ret && i < v; i++)
			console_say(" %02x", r[i]);
		console_say("\n");
		return;
	}
	for (; n < sizeof w && console_parse_num(&args, 16, &v) && v < 256; n++)
		w[n] = (uint8_t)v;
	if (!n) {
		console_say("m4: 1 to %u bytes\n", (unsigned)sizeof w);
		return;
	}
	console_say("m4: write %02lx %02lx, %u bytes: %d\n", bank, offset, n,
		    hub_raw((uint8_t)bank, (uint8_t)offset, w, n, NULL, 0));
}

static void cmd_amp(const char *args)
{
	uint16_t rev;
	int r = speaker_probe(&rev);
	if (r)
		console_say("amp: no answer (%d)\n", r);
	else
		console_say("amp: revision %04x\n", rev);
}

static void cmd_buzz(const char *args)
{
	static uint16_t ms;
	uint32_t n = 300;
	if (*args && !console_parse_num(&args, 10, &n)) {
		console_say("usage: buzz [ms]\n");
		return;
	}
	ms = (uint16_t)(n > 5000 ? 5000 : n);
	haptics_play(&ms, 1);
	console_say("buzz %u ms\n", ms);
}

static void xml_text(char *out, size_t size, size_t *len, const char *s)
{
	for (; *s && *len + 7 < size; s++) {
		const char *e = *s == '&' ? "&amp;" :
				*s == '<' ? "&lt;" :
				*s == '>' ? "&gt;" :
					    NULL;
		if (!e) {
			out[(*len)++] = *s;
			continue;
		}
		memcpy(out + *len, e, strlen(e));
		*len += strlen(e);
	}
}

/* Plays the phone's part of the media service: the volume, whether it
 * plays, and the title and artist. */
static void cmd_media(const char *args)
{
	uint32_t vol, playing;
	if (!console_parse_num(&args, 10, &vol) || !console_parse_num(&args, 10, &playing)) {
		console_say("usage: media <volume> <playing> <title>|<artist>\n");
		return;
	}
	args = console_skip_spaces(args);
	const char *bar = strchr(args, '|');
	unsigned tn = bar ? (unsigned)(bar - args) : (unsigned)strlen(args);
	uint8_t v = (uint8_t)(vol > 100 ? 100 : vol), p = playing != 0;
	media_write(0x7001, (const uint8_t *)args, tn);
	media_write(0x7003, (const uint8_t *)(bar ? bar + 1 : ""),
		    bar ? (unsigned)strlen(bar + 1) : 0);
	media_write(0x7004, &p, 1);
	media_write(0x7006, &v, 1);
}

static void cmd_notify(const char *args)
{
	static uint32_t tests;
	char msg[600];
	size_t n;
	uint32_t i;
	if (!strncmp(args, "remove", 6)) {
		args += 6;
		if (!console_parse_num(&args, 10, &i) || !i) {
			console_say("usage: notify remove <n>\n");
			return;
		}
		n = (size_t)snprintf(msg, sizeof msg, "<removed><id>-%lu</id></removed>",
				     (unsigned long)i);
		notify_feed((const uint8_t *)msg, (unsigned)n);
		console_say("removed test %lu\n", (unsigned long)i);
		return;
	}
	i = ++tests;
	n = (size_t)snprintf(
		msg, sizeof msg,
		"<insert><id>-%lu</id><pn>console</pn><an>Console</an><ai>ios-mail</ai>"
		"<su>Test %lu</su><bo>",
		(unsigned long)i, (unsigned long)i);
	if (*args)
		xml_text(msg, sizeof msg - 32, &n, args);
	else
		n += (size_t)snprintf(msg + n, sizeof msg - n, "Test notification %lu",
				      (unsigned long)i);
	n += (size_t)snprintf(msg + n, sizeof msg - n, "</bo><vb>normal</vb></insert>");
	notify_feed((const uint8_t *)msg, (unsigned)n);
	console_say("test %lu\n", (unsigned long)i);
}

#define AGENDA_USAGE "[add <yyyy-mm-dd> <hh:mm> <hh:mm> [title] | del <n>]"

/* The agenda's events numbered from 1, or one added or deleted: the
 * watch cannot type, so this is where an event gets its title. */
static void cmd_agenda(const char *args)
{
	struct agenda_event e;
	uint32_t n;
	if (!strncmp(args, "add ", 4)) {
		if (!agenda_parse(console_skip_spaces(args + 4), &e)) {
			console_say("usage: agenda " AGENDA_USAGE "\n");
			return;
		}
		int i = agenda_set(AGENDA_EVENTS, &e);
		if (i < 0)
			console_say("agenda: full\n");
		else
			console_say("added %d\n", i + 1);
		return;
	}
	if (!strncmp(args, "del", 3)) {
		args += 3;
		if (!console_parse_num(&args, 10, &n) || !n || n > agenda_count()) {
			console_say("usage: agenda " AGENDA_USAGE "\n");
			return;
		}
		agenda_delete(n - 1);
		console_say("deleted %u\n", (unsigned)n);
		return;
	}
	if (*args) {
		console_say("usage: agenda " AGENDA_USAGE "\n");
		return;
	}
	for (unsigned i = 0; i < agenda_count(); i++) {
		const struct agenda_event *a = agenda_get(i);
		console_say("%u %04u-%02u-%02u %02u:%02u-%02u:%02u %s\n", i + 1, a->year, a->month,
			    a->day, a->start / 60, a->start % 60, a->end / 60, a->end % 60,
			    a->title);
	}
	if (!agenda_count())
		console_say("no events\n");
}

#if UI_LAYER_SIZE
static void cmd_uibench(const char *args)
{
	uint32_t p = 0, gpu = 0, n = 10;
	if (!console_parse_num(&args, 10, &p) || p >= UI_PANELS ||
	    !console_parse_num(&args, 10, &gpu) ||
	    (*console_skip_spaces(args) && !console_parse_num(&args, 10, &n)) || !n) {
		console_say("usage: uibench <0-%u> <0 cpu | 1 gpu> [times]\n", UI_PANELS - 1);
		return;
	}
	uint32_t t0 = time_us();
	for (uint32_t i = 0; i < n; i++) {
		ui_repaint(p, gpu);
		wdt_feed();
	}
	paint_wait();
	console_say("panel %lu: %lu us per repaint\n", p, (time_us() - t0) / n);
}

static void cmd_bands(const char *args)
{
	static const char *const kinds[] = { [FRAME_BANDS_SCAN] = "scan",
					     [FRAME_BANDS_PAINTED] = "painted",
					     [FRAME_BANDS_VERIFY] = "verify" };
	const char *o = console_skip_spaces(args);
	unsigned i = 0;
	while (*o && i < ARRAY_SIZE(kinds) && strcmp(o, kinds[i]))
		i++;
	if (i == ARRAY_SIZE(kinds)) {
		console_say("usage: bands [scan | painted | verify]\n");
		return;
	}
	if (*o)
		frame_bands((int)i);
	console_say("bands %s\n", kinds[frame_bands_now()]);
}
#endif

#ifdef SGX_BASE
/* A red triangle on a ground of the given colour (blue-grey if none),
 * drawn by the GPU into the back buffer, apex up: its y is flipped for
 * GL's origin in the bottom row, as every vertex of a frame is. Red and
 * blue swapped, or the picture upside down, show at a glance. Both
 * buffers are read back into the log, so two runs in other colours show
 * whether each buffer holds its own frame. */
static void sgx_tri(const char *arg)
{
	/* clang-format off */
	static const float verts[] = {
		-0.8f, -0.8f, 1.0f, 0.0f, 0.0f, 1.0f,
		0.8f, -0.8f, 1.0f, 0.0f, 0.0f, 1.0f,
		0.0f, 0.8f, 1.0f, 0.0f, 0.0f, 1.0f,
	};
	/* clang-format on */
	const uint32_t bytes = SGX_DRAW_SIZE * SGX_DRAW_SIZE * 4;
	uint32_t clear = 0xff4080bf;
	if (*arg) {
		char *end;
		clear = 0xff000000 | (uint32_t)strtoul(arg, &end, 16);
		if (*end) {
			console_say("usage: sgx tri [rrggbb]\n");
			return;
		}
	}
	struct sgx_times t;
	uint32_t *buf = display_backbuffer(), fb_gpu, vgpu;
	float *v;
	bool was = sgx_running();
	if (!sgx_start()) {
		console_say("failed, see the log\n");
		return;
	}
	if (!sgx_draw_setup() || !(fb_gpu = sgx_draw_map(FB_BASE, FB_SIZE)) ||
	    !(v = sgx_draw_vertices(sizeof verts, &vgpu))) {
		if (!was)
			sgx_stop();
		console_say("failed, see the log\n");
		return;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(verts); i++)
		v[i] = i % 6 == 1 ? -verts[i] : verts[i];
	const struct sgx_draw d = { .verts = vgpu, .count = 3, .kind = SGX_DRAW_FLAT };
	const struct sgx_frame f = { clear, &d, 1 };
	uint32_t gpu = fb_gpu + ((uint32_t)(uintptr_t)buf - FB_BASE);
	dcache_clean_invalidate_range(buf, bytes);
	sgx_draw_target(gpu);
	bool ok = sgx_draw_frame(&f, &t);
	if (!ok) {
		log_printf("sgx: %s\n", sgx_draw_failure());
		if (sgx_draw_refused()) {
			if (!was)
				sgx_stop();
		} else {
			sgx_log_state();
			sgx_halt();
		}
	}
	dcache_invalidate_range(buf, bytes);
	if (!ok) {
		console_say("no frame, see the log\n");
		return;
	}
	display_flip();
	frame_hold(10000);
	log_printf("sgx: frame into %08lx: geometry %lu us, render %lu us\n", gpu, t.ta_us,
		   t.render_us);
	for (unsigned i = 0; i < 2; i++) {
		const uint32_t *b = fb.buf[i];
		dcache_clean_invalidate_range(b, bytes);
		log_printf("sgx: buffer %u%s: ground %08lx, triangle %08lx\n", i,
			   b == buf ? " (this frame)" : "", b[160 * fb.stride + 4],
			   b[200 * fb.stride + 160]);
	}
	console_say("geometry %lu us, render %lu us\n", t.ta_us, t.render_us);
}

/* A 320x320 texture of rows drawn over the whole back buffer, texel for
 * pixel, each texel holding its place: bytes x, y, the high bits of
 * both, 255. A few pixels read back show in the log whether texels land
 * where they belong and in which byte order, for the format byte given
 * in hex (0d if none). */
static void sgx_tex(const char *arg)
{
	static uint32_t tex_gpu, tex_gen;
	static uint8_t *tex;
	static const uint16_t at[][2] = { { 0, 0 },    { 1, 0 },     { 0, 1 },   { 37, 5 },
					  { 300, 17 }, { 160, 160 }, { 7, 290 }, { 319, 319 } };
	const uint32_t bytes = SGX_DRAW_SIZE * SGX_DRAW_SIZE * 4;
	char *end;
	unsigned long format = *arg ? strtoul(arg, &end, 16) : 0x0d;
	if (*arg && (*end || format > 0xff)) {
		console_say("usage: sgx tex [format byte]\n");
		return;
	}
	struct sgx_times t;
	uint32_t *buf = display_backbuffer(), fb_gpu, vgpu;
	float *v;
	bool was = sgx_running();
	if (!sgx_start()) {
		console_say("failed, see the log\n");
		return;
	}
	bool set = sgx_draw_setup();
	if (tex_gen != sgx_generation())
		tex_gpu = 0;
	if (set && !tex_gpu) {
		void *cpu;
		if ((tex_gpu = sgx_draw_alloc(bytes, &cpu))) {
			tex = cpu;
			tex_gen = sgx_generation();
		}
	}
	if (!set || !tex_gpu || !(fb_gpu = sgx_draw_map(FB_BASE, FB_SIZE)) ||
	    !(v = sgx_draw_vertices(3 * 24 + 6 * 16, &vgpu))) {
		if (!was)
			sgx_stop();
		console_say("failed, see the log\n");
		return;
	}
	for (uint32_t y = 0; y < SGX_DRAW_SIZE; y++)
		for (uint32_t x = 0; x < SGX_DRAW_SIZE; x++) {
			uint8_t *p = &tex[(y * SGX_DRAW_SIZE + x) * 4];
			p[0] = (uint8_t)x;
			p[1] = (uint8_t)y;
			p[2] = (uint8_t)(x >> 8 | (y >> 8) << 4);
			p[3] = 255;
		}
	/* A flat triangle of no area first, as a frame starts with one. */
	memset(v, 0, 3 * 24);
	static const float quad[6][2] = {
		{ 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 }
	};
	float *q = v + 18;
	for (unsigned i = 0; i < 6; i++, q += 4) {
		q[0] = quad[i][0] * 2.0f - 1.0f;
		q[1] = quad[i][1] * 2.0f - 1.0f;
		q[2] = quad[i][0];
		q[3] = quad[i][1];
	}
	const struct sgx_draw d[2] = {
		{ .verts = vgpu, .count = 3, .kind = SGX_DRAW_FLAT },
		{ .verts = vgpu + 72,
		  .count = 6,
		  .kind = SGX_DRAW_TEXTURED,
		  .blend = true,
		  .tex = tex_gpu,
		  .width = SGX_DRAW_SIZE,
		  .height = SGX_DRAW_SIZE,
		  .alpha = 255 },
	};
	const struct sgx_frame f = { 0xff000000, d, 2 };
	uint32_t gpu = fb_gpu + ((uint32_t)(uintptr_t)buf - FB_BASE);
	dcache_clean_invalidate_range(buf, bytes);
	sgx_draw_rows_format((uint8_t)format);
	sgx_draw_target(gpu);
	bool ok = sgx_draw_frame(&f, &t);
	sgx_draw_rows_format(0x0d);
	if (!ok) {
		log_printf("sgx: %s\n", sgx_draw_failure());
		if (sgx_draw_refused()) {
			if (!was)
				sgx_stop();
		} else {
			sgx_log_state();
			sgx_halt();
		}
	}
	dcache_invalidate_range(buf, bytes);
	if (!ok) {
		console_say("no frame, see the log\n");
		return;
	}
	display_flip();
	frame_hold(10000);
	for (unsigned i = 0; i < ARRAY_SIZE(at); i++)
		log_printf("sgx: format %02lx: pixel %u,%u holds %08lx\n", format, at[i][0],
			   at[i][1], buf[at[i][1] * fb.stride + at[i][0]]);
	console_say("geometry %lu us, render %lu us\n", t.ta_us, t.render_us);
}

/* A layer drawn onto itself, kept outside a square and painted over
 * inside it, as a scene that redraws only a damaged part of a layer
 * would: a 320x320 buffer of the GPU's whose every pixel differs (R x,
 * G y, B x ^ y with the high bits of both in its two lowest bits) is
 * the frame's target and its one texture, texel for pixel, outside the
 * square (96,96)-(224,224); a flat red quad fills the square. The
 * format byte of the texture is given in hex (0d if none): the pixels
 * outside come back the same, with red and blue swapped, or wrong. */
static uint32_t copy_pixel(uint32_t x, uint32_t y)
{
	return 0xff000000 | (x & 0xff) << 16 | (y & 0xff) << 8 | ((x ^ y) & 0xfc) | x >> 8 |
	       (y >> 8) << 1;
}

static void sgx_copy(const char *arg)
{
	static uint32_t buf_gpu, buf_gen;
	static uint32_t *buf;

	enum {
		N = SGX_DRAW_SIZE,
		LO = 96,
		HI = 224,
		SHOWN = 4
	};

	const uint32_t bytes = N * N * 4, flat = 0xffff0000;
	/* The four bands round the square: x0, y0, x1, y1. */
	static const uint16_t bands[4][4] = {
		{ 0, 0, N, LO }, { 0, HI, N, N }, { 0, LO, LO, HI }, { HI, LO, N, HI }
	};
	static const float quad[6][2] = {
		{ 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 }
	};
	char *end;
	unsigned long format = *arg ? strtoul(arg, &end, 16) : 0x0d;
	if (*arg && (*end || format > 0xff)) {
		console_say("usage: sgx copy [format byte]\n");
		return;
	}
	struct sgx_times t;
	uint32_t vgpu;
	float *v;
	bool was = sgx_running();
	if (!sgx_start()) {
		console_say("failed, see the log\n");
		return;
	}
	bool set = sgx_draw_setup();
	if (buf_gen != sgx_generation())
		buf_gpu = 0;
	if (set && !buf_gpu) {
		void *cpu;
		if ((buf_gpu = sgx_draw_alloc(bytes, &cpu))) {
			buf = cpu;
			buf_gen = sgx_generation();
		}
	}
	if (!set || !buf_gpu || !(v = sgx_draw_vertices(3 * 24 + 24 * 16 + 6 * 24, &vgpu))) {
		if (!was)
			sgx_stop();
		console_say("failed, see the log\n");
		return;
	}
	for (uint32_t y = 0; y < N; y++)
		for (uint32_t x = 0; x < N; x++)
			buf[y * N + x] = copy_pixel(x, y);
	/* Positions and texels in the buffer's own rows: the first row is
	 * clip-space y = -1 and texture v = 0 alike. */
	memset(v, 0, 3 * 24);
	float *q = v + 18;
	for (unsigned b = 0; b < 4; b++)
		for (unsigned i = 0; i < 6; i++, q += 4) {
			float x = quad[i][0] ? bands[b][2] : bands[b][0],
			      y = quad[i][1] ? bands[b][3] : bands[b][1];
			q[0] = x / (N / 2) - 1.0f;
			q[1] = y / (N / 2) - 1.0f;
			q[2] = x / N;
			q[3] = y / N;
		}
	for (unsigned i = 0; i < 6; i++, q += 6) {
		q[0] = (quad[i][0] ? HI : LO) / (float)(N / 2) - 1.0f;
		q[1] = (quad[i][1] ? HI : LO) / (float)(N / 2) - 1.0f;
		q[2] = 1.0f;
		q[3] = 0.0f;
		q[4] = 0.0f;
		q[5] = 1.0f;
	}
	const struct sgx_draw d[3] = {
		{ .verts = vgpu, .count = 3, .kind = SGX_DRAW_FLAT },
		{ .verts = vgpu + 72,
		  .count = 24,
		  .kind = SGX_DRAW_TEXTURED,
		  .blend = true,
		  .tex = buf_gpu,
		  .width = N,
		  .height = N,
		  .alpha = 255 },
		{ .verts = vgpu + 72 + 24 * 16, .count = 6, .kind = SGX_DRAW_FLAT },
	};
	const struct sgx_frame f = { 0, d, 3 };
	dcache_clean_range(buf, bytes);
	sgx_draw_rows_format((uint8_t)format);
	sgx_draw_target(buf_gpu);
	bool ok = sgx_draw_frame(&f, &t);
	sgx_draw_rows_format(0x0d);
	if (!ok) {
		log_printf("sgx: %s\n", sgx_draw_failure());
		if (sgx_draw_refused()) {
			if (!was)
				sgx_stop();
		} else {
			sgx_log_state();
			sgx_halt();
		}
		console_say("no frame, see the log\n");
		return;
	}
	dcache_invalidate_range(buf, bytes);
	uint32_t same = 0, swapped = 0, wrong = 0, filled = 0, swapped_in = 0, wrong_in = 0;
	unsigned shown[2] = { 0 };
	console_say("format %02lx: geometry %lu us, render %lu us\n", format, t.ta_us, t.render_us);
	for (uint32_t y = 0; y < N; y++)
		for (uint32_t x = 0; x < N; x++) {
			bool in = x >= LO && x < HI && y >= LO && y < HI;
			uint32_t want = in ? flat : copy_pixel(x, y), got = buf[y * N + x];
			uint32_t rb = (want & 0xff00ff00) | (want & 0xff) << 16 |
				      (want >> 16 & 0xff);
			if (got == want) {
				same += !in;
				filled += in;
				continue;
			}
			if (got == rb) {
				swapped += !in;
				swapped_in += in;
				continue;
			}
			wrong += !in;
			wrong_in += in;
			if (shown[in]++ < SHOWN)
				console_say("  %lu,%lu %s: want %08lx got %08lx\n", x, y,
					    in ? "inside" : "outside", want, got);
		}
	console_say(
		"outside: %lu same, %lu red and blue swapped, %lu wrong; inside: %lu red, %lu blue, %lu wrong\n",
		same, swapped, wrong, filled, swapped_in, wrong_in);
}

static void cmd_sgx(const char *args)
{
	struct sgx_info info;
	args = console_skip_spaces(args);
	if (!strncmp(args, "tri", 3) && (!args[3] || args[3] == ' ')) {
		sgx_tri(console_skip_spaces(args + 3));
	} else if (!strncmp(args, "tex", 3) && (!args[3] || args[3] == ' ')) {
		sgx_tex(console_skip_spaces(args + 3));
	} else if (!strncmp(args, "copy", 4) && (!args[4] || args[4] == ' ')) {
		sgx_copy(console_skip_spaces(args + 4));
	} else if (!strncmp(args, "compose overlap", 15) && (!args[15] || args[15] == ' ')) {
		const char *o = console_skip_spaces(args + 15);
		if (*o && strcmp(o, "on") && strcmp(o, "off")) {
			console_say("usage: sgx compose overlap [on | off]\n");
			return;
		}
		if (*o)
			sgx_compose_overlap(!strcmp(o, "on"));
		console_say("compose overlap %s\n", sgx_compose_overlap_on() ? "on" : "off");
	} else if (!strncmp(args, "mesh", 4) && (!args[4] || args[4] == ' ')) {
		const char *o = console_skip_spaces(args + 4);
		if (*o && strcmp(o, "keep") && strcmp(o, "build")) {
			console_say("usage: sgx mesh [keep | build]\n");
			return;
		}
		if (*o)
			frame_mesh_reuse(!strcmp(o, "keep"));
		console_say("mesh %s\n",
			    frame_mesh_reuse_on() ? "kept while it stays" : "built every frame");
	} else if (!strncmp(args, "bins", 4) && (!args[4] || args[4] == ' ')) {
		char *end;
		unsigned long bins = strtoul(console_skip_spaces(args + 4), &end, 10),
			      min = *end ? strtoul(end, &end, 10) : 0;
		if ((bins != 1 && bins != 2 && bins != 4) || *console_skip_spaces(end)) {
			console_say("usage: sgx bins <1 | 2 | 4> [from px]\n");
			return;
		}
		ui_glyph_bins(bins, min);
		console_say("glyphs at %lu positions per pixel from %lu px\n", bins, min);
	} else if (!strncmp(args, "paint atlas", 11) && (!args[11] || args[11] == ' ')) {
		uint32_t w, h, mw, mh;
		const char *o = console_skip_spaces(args + 11);
		if (*o) {
			char *end;
			unsigned long aw = strtoul(o, &end, 10),
				      ah = *end == 'x' ? strtoul(end + 1, &end, 10) : 0;
			if (*end || !paint_atlas(aw, ah)) {
				console_say(
					"usage: sgx paint atlas [<width>x<height>]: a width of a multiple of 32 below 512, "
					"neither a power of two\n");
				return;
			}
		}
		paint_atlas_size(&w, &h, &mw, &mh);
		console_say("atlas %lux%lu, in use %lux%lu\n", w, h, mw, mh);
	} else if (!strncmp(args, "paint", 5) && (!args[5] || args[5] == ' ')) {
		static const char *const modes[] = { [PAINT_MODE_SOFT] = "soft",
						     [PAINT_MODE_GPU] = "gpu",
						     [PAINT_MODE_NULL] = "null" };
		const char *m = console_skip_spaces(args + 5);
		unsigned i = 0;
		if (!strncmp(m, "overlap", 7) && (!m[7] || m[7] == ' ')) {
			const char *o = console_skip_spaces(m + 7);
			if (*o && strcmp(o, "on") && strcmp(o, "off")) {
				console_say("usage: sgx paint overlap [on | off]\n");
				return;
			}
			if (*o)
				paint_overlap(!strcmp(o, "on"));
			console_say("overlap %s\n", paint_overlap_on() ? "on" : "off");
			return;
		}
		while (*m && i < ARRAY_SIZE(modes) && strcmp(m, modes[i]))
			i++;
		if (i == ARRAY_SIZE(modes)) {
			console_say("usage: sgx paint [gpu | soft | null | overlap [on | off]]\n");
			return;
		}
		if (*m)
			paint_mode((int)i);
		console_say("paint %s%s%s\n", modes[paint_mode_now()],
			    paint_overlap_on() ? ", overlap" : "",
			    paint_gpu_lost() ? ", the CPU since a failed scene" : "");
	} else if (!strcmp(args, "off")) {
		sgx_compose(false);
		console_say("off\n");
	} else if (!strcmp(args, "ui on") || !strcmp(args, "ui off")) {
		bool on = args[4] == 'n';
		console_say("%s\n", sgx_compose(on) == on ?
					    (on ? "frames on the GPU" : "frames on the CPU") :
					    "failed, see the log");
	} else if (!strcmp(args, "ui")) {
		console_say("frames on the %s\n", sgx_compose_on() ? "GPU" : "CPU");
	} else if (!strcmp(args, "inval on") || !strcmp(args, "inval off")) {
		sgx_draw_inval_data(args[7] == 'n');
		console_say("data caches %sinvalidated every frame\n",
			    args[7] == 'n' ? "" : "not ");
	} else if (!strcmp(args, "inval")) {
		console_say("data caches %sinvalidated every frame\n",
			    sgx_draw_inval_data_on() ? "" : "not ");
	} else if (!strcmp(args, "state")) {
		sgx_log_state();
		console_say("in the log\n");
	} else if (*args)
		console_say(
			"usage: sgx [off | state | tri [rrggbb] | tex [format] | copy [format] | paint [gpu | soft | null | "
			"overlap [on | off] | atlas [WxH]] | compose overlap [on | off] | "
			"mesh [keep | build] | bins <1 | 2 | 4> [from px] | ui [on | off] | inval [on | off]]\n");
	else if (!sgx_start() || !sgx_query(&info))
		console_say("failed, see the log\n");
	else
		console_say(
			"core %08lx revision %08lx, software %08lx build %lu for core %lu revision %lu, options %08lx, structs %s, "
			"up in %lu us\n",
			info.core_id, info.core_revision, info.ddk_version, info.ddk_build,
			info.software_core, info.software_revision, info.build_options,
			info.structs_match ? "match" : "differ", info.start_us);
}
#endif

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

static void cmd_rm(const char *args)
{
	if (!*args) {
		console_say("usage: rm <file>\n");
		return;
	}
	const char *why = adb_fs_rm(args);
	if (why)
		console_say("rm: %s: %s\n", args, why);
}

static void cmd_echo(const char *args)
{
	console_say("%s\n", args);
}

const struct console_command storage_commands[] = {
#ifdef SOC_RESET_WATCH
	{ "reset", "", cmd_reset },
#endif
#ifndef SOC_NO_EMMC
	{ "emmc", "[safe]", cmd_emmc },
	{ "part", "", cmd_part },
	{ "emmcrd", "<partition> <sector> [count]", cmd_emmcrd },
	{ "fs", "", cmd_fs },
	{ "ls", "[userdata:]<path>", cmd_ls },
	{ "cat", "[userdata:]<path>", cmd_cat },
#endif
	{ "store", "", cmd_store },
	{ "rm", "<file>", cmd_rm },
#ifndef SOC_NO_EMMC
	{ "emmctest", "", cmd_emmctest },
#endif
	{ "kv", "[set <key> <text> | del <key>]", cmd_kv },
	{ "btinfo", "", cmd_btinfo },
	{ 0 },
};

const struct console_command hub_commands[] = {
	{ "amp", "", cmd_amp },
	{ "buzz", "[ms]", cmd_buzz },
	{ "hub",
	  "[send <hex bytes> | mode 1|2|3 | timepiece | pressure | mask on|off | turnaround <us> | steps lp|normal|threshold <mg>|wm <bytes> | smd off|short|long]",
	  cmd_hub },
	{ "m4", "rd <bank> <offset> <n> | wr <bank> <offset> <bytes> | pm 0|1", cmd_m4 },
	{ 0 },
};

const struct console_command app_commands[] = {
	{ "touch", "tap <x> <y> | swipe <x0> <y0> <x1> <y1> [ms]", cmd_touch },
	{ "prof", "[samples]", cmd_prof },
	{ "frames", "[count]", cmd_frames },
	{ "shot", "[layer [n]]", cmd_shot },
	{ "notify", "[text] | remove <n>", cmd_notify },
	{ "agenda", AGENDA_USAGE, cmd_agenda },
	{ "media", "<volume> <playing> <title>|<artist>", cmd_media },
#if UI_LAYER_SIZE
	{ "uibench", "<panel> <gpu> [times]", cmd_uibench },
	{ "bands", "[scan | painted | verify]", cmd_bands },
#endif
	{ 0 },
};

#ifdef SGX_BASE
static const struct console_command sgx_commands[] = {
	{ "sgx",
	  "[off | state | tri [rrggbb] | tex [format] | copy [format] | paint [gpu | soft | null | overlap [on | off] | "
	  "atlas [WxH]] | compose overlap [on | off] | mesh [keep | build] | bins <1 | 2 | 4> "
	  "[from px] | ui [on | off] | inval [on | off]]",
	  cmd_sgx },
	{ 0 },
};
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
	hw_commands[], bt_commands[];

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
