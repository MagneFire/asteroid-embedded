#include <string.h>
#include "asteroid.h"
#include "actions.h"
#include "storage/storage.h"
#include "storage/update.h"
#include "usb/adb.h"
#include "console/console.h"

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
	int ret = emmc_init(strcmp(args, "safe") != 0);
	const struct emmc_info *card = emmc_get_card();
	console_say("host: mci %08lx caps %08lx, %u-bit, %lu Hz%s\n", card->mci_version, card->caps,
		    card->bus_width, card->clock_hz, card->high_speed ? ", HS" : "");
	if (ret) {
		console_say("init failed: %d (log has details)\n", ret);
		return;
	}
	char pnm[7];
	for (int i = 0; i < 6; i++)
		pnm[i] = (char)bits(card->cid, 96 - i * 8, 8);
	pnm[6] = 0;
	const uint8_t *ext_csd = card->ext_csd;
	console_say("cid: mid %02lx oid %02lx name %s rev %lu.%lu serial %08lx date %lu/%lu\n",
		    bits(card->cid, 120, 8), bits(card->cid, 104, 8), pnm, bits(card->cid, 52, 4),
		    bits(card->cid, 48, 4), bits(card->cid, 16, 32), bits(card->cid, 12, 4),
		    bits(card->cid, 8, 4));
	console_say("csd: structure %lu spec %lu tran_speed %02lx\n", bits(card->csd, 126, 2),
		    bits(card->csd, 122, 4), bits(card->csd, 96, 8));
	console_say("ocr %08lx, %lu sectors = %lu MiB\n", card->ocr, card->sectors,
		    card->sectors / 2048);
	console_say("ext_csd: rev %u card_type %02x hs_timing %u bus_width %u part_config %02x\n",
		    ext_csd[192], ext_csd[196], ext_csd[185], ext_csd[183], ext_csd[179]);
	console_say(
		"ext_csd: boot %u x 128 KiB, rpmb %u x 128 KiB, rst_n %u, wr_rel %02x/%02x, erase_grp_def %u\n",
		ext_csd[226], ext_csd[168], ext_csd[162], ext_csd[166], ext_csd[167], ext_csd[175]);
	console_say("ext_csd: pre_eol %u life %u/%u, fw %02x%02x%02x%02x%02x%02x%02x%02x\n",
		    ext_csd[267], ext_csd[268], ext_csd[269], ext_csd[254], ext_csd[255],
		    ext_csd[256], ext_csd[257], ext_csd[258], ext_csd[259], ext_csd[260],
		    ext_csd[261]);
}

static bool storage_ready(void)
{
	const struct emmc_info *card = emmc_get_card();
	int ret = 0;
	if (!card->ready && (ret = emmc_init(true))) {
		console_say("emmc init failed: %d\n", ret);
		return false;
	}
	if (!emmc_part_get_count() && (ret = emmc_part_scan())) {
		console_say("no usable GPT: %d\n", ret);
		return false;
	}
	return true;
}

static void cmd_part(const char *args)
{
	if (!storage_ready())
		return;
	for (unsigned i = 0; i < emmc_part_get_count(); i++) {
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
		console_say_usage();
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
	int ret = emmc_read(first + off, count, buf);
	if (ret) {
		console_say("read failed: %d\n", ret);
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
	int ret = ext4_lookup(fs, rest, in);
	if (ret) {
		console_say("%s: %s\n", rest, ext4_strerror(ret));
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
	int ret = ext4_list(fs, &in, ls_fn, NULL);
	if (ret)
		console_say("%s\n", ext4_strerror(ret));
}

static void cmd_cat(const char *args)
{
	struct ext4_inode in;
	struct ext4 *fs = lookup(args, &in);
	if (!fs)
		return;
	static char buf[2048];
	int ret = ext4_read(fs, &in, 0, buf, sizeof buf - 1);
	if (ret < 0) {
		console_say("%s\n", ext4_strerror(ret));
		return;
	}
	for (int i = 0; i < ret; i++)
		if ((buf[i] < 0x20 || buf[i] >= 0x7f) && buf[i] != '\n' && buf[i] != '\t')
			buf[i] = '.';
	buf[ret] = 0;
	for (int i = 0; i < ret; i += 160)
		console_say("%.160s", buf + i);
	if (ret && buf[ret - 1] != '\n')
		console_say("\n");
	if (in.size > (uint64_t)ret)
		console_say("[%lu of %lu bytes]\n", (uint32_t)ret, (uint32_t)in.size);
}

static void cmd_fs(const char *args)
{
	if (storage_mount()) {
		console_say("storage not mounted (see log)\n");
		return;
	}
	struct ext4 *volumes[2] = { storage_get_userdata(), storage_get_rootfs() };
	for (int i = 0; i < 2; i++) {
		if (i && volumes[1] == volumes[0])
			break;
		struct ext4 *volume = volumes[i];
		console_say(
			"%s: label '%s' bs %lu blocks %lu inodes %lu isize %lu desc %lu state %04x\n",
			volume->name, volume->label, volume->block_size, (uint32_t)volume->blocks,
			volume->inodes, volume->inode_size, volume->desc_size, volume->state);
		console_say("  compat %08lx incompat %08lx ro_compat %08lx mount_opts %08lx%s\n",
			    volume->compat, volume->incompat, volume->ro_compat,
			    volume->default_mount_opts,
			    (volume->incompat & EXT4_INCOMPAT_RECOVER) ? " NEEDS RECOVERY" : "");
	}
	console_say("AsteroidOS root: %s\n", storage_get_rootfs_where());
}
#endif

static void cmd_store(const char *args)
{
	int ret = store_open();
	const struct store_info *store = store_get_info();
	if (ret) {
		console_say("no store (%s): %s\n", store->part ? store->part : "-",
			    store->why ? store->why : "storage not mounted");
		return;
	}
	console_say("%lu bytes in %s, %s%s\n", store->size, store->part ? store->part : "-",
		    store->writable ? "writable" : "read-only: ", store->why ? store->why : "");
	for (unsigned i = 0; i < store->nsegs; i++)
		console_say("  offset %7lu: lba %8lu + %lu\n", store->segs[i].off,
			    store->segs[i].lba, store->segs[i].count);
}

#ifndef SOC_NO_EMMC
static void cmd_emmctest(const char *args)
{
	if (store_open() || !store_get_info()->writable) {
		console_say("store not writable\n");
		return;
	}
	static uint8_t save[4096], pat[4096], back[4096];
	uint32_t off = store_get_info()->size - sizeof save;
	int ret = store_read(off, save, sizeof save);
	for (uint32_t i = 0; i < sizeof pat; i++)
		pat[i] = (uint8_t)(i * 7 + time_us());
	uint32_t t0 = time_us();
	if (!ret)
		ret = store_write(off, pat, sizeof pat);
	uint32_t t1 = time_us();
	if (!ret)
		ret = store_read(off, back, sizeof back);
	bool same = !ret && !memcmp(pat, back, sizeof pat);
	int r2 = store_write(off, save, sizeof save);
	if (!r2)
		r2 = store_read(off, back, sizeof back);
	bool restored = !r2 && !memcmp(save, back, sizeof save);
	console_say("write %d (%lu us), compare %s, restore %s\n", ret, t1 - t0,
		    same ? "ok" : "FAILED", restored ? "ok" : "FAILED");
}

static void cmd_update(const char *args)
{
	update_command(args, console_say);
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
	int ret;
	if (!*op) {
		ret = kv_each(kv_fn, NULL);
		if (!ret)
			console_say("seq %lu\n", kv_get_seq());
	} else if (!strcmp(op, "set") && *key) {
		ret = kv_set(key, args, (unsigned)strlen(args));
	} else if (!strcmp(op, "del") && *key) {
		ret = kv_del(key);
	} else {
		console_say_usage();
		return;
	}
	if (ret)
		console_say("kv: %d\n", ret);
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
	int ret = ext4_read(b->fs, &in, 0, info, sizeof info - 1);
	if (ret < 0)
		return;
	info[ret] = 0;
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
		int ret = ext4_read(fs, &in, 0, addr, 17);
		console_say("bluetooth_address: %s\n", ret == 17 ? addr : "unreadable");
	}
	fs = lookup("/var/lib/bluetooth", &in);
	if (!fs)
		return;
	struct btscan b = { fs, "" };
	ext4_list(fs, &in, bt_adapter_fn, &b);
}

static void cmd_rm(const char *args)
{
	if (!*args) {
		console_say_usage();
		return;
	}
	const char *why = adb_fs_rm(args);
	if (why)
		console_say("rm: %s: %s\n", args, why);
}

const struct console_command storage_commands[] = {
#ifdef SOC_RESET_WATCH
	{ "reset", "", cmd_reset },
#endif
#ifndef SOC_NO_EMMC
	{ "emmc", "[safe]", cmd_emmc },
	{ "part", "", cmd_part },
	{ "emmcrd", "<partition> <sector> [count 1-8]", cmd_emmcrd },
	{ "fs", "", cmd_fs },
	{ "ls", "[userdata:]<path>", cmd_ls },
	{ "cat", "[userdata:]<path>", cmd_cat },
#endif
	{ "store", "", cmd_store },
	{ "rm", "<file>", cmd_rm },
#ifndef SOC_NO_EMMC
	{ "emmctest", "", cmd_emmctest },
	{ "update", "check | flash <number from check> | ramboot <number from check>", cmd_update },
#endif
	{ "kv", "[set <key> <text> | del <key>]", cmd_kv },
	{ "btinfo", "", cmd_btinfo },
	{ 0 },
};
