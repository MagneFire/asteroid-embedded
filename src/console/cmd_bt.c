#include <string.h>
#include "asteroid.h"
#include "bt/bt.h"
#include "console.h"

static bool parse_bdaddr(const char *s, uint8_t a[6])
{
	for (int i = 0; i < 6; i++) {
		char *end;
		unsigned long v = strtoul(s, &end, 16);
		if (end == s || end - s > 2 || v > 0xff || (i < 5 ? *end != ':' : *end != 0))
			return false;
		a[i] = (uint8_t)v;
		s = end + 1;
	}
	return true;
}

static void say_addr(const char *what, const uint8_t *a, unsigned type)
{
	console_say("%s%02x:%02x:%02x:%02x:%02x:%02x (type %u)\n", what, a[5], a[4], a[3], a[2],
		    a[1], a[0], type);
}

static void bt_adv_say(const struct bt_status *s)
{
	static const char *const tiers[] = { "fast", "slow", "idle", "fixed" };
	console_say("advertising %s, %u-%u ms", tiers[s->adv.tier], s->adv.itvl_min * 5u / 8,
		    s->adv.itvl_max * 5u / 8);
	if (s->adv_fast_ms)
		console_say(", fast for %lu ms more", s->adv_fast_ms);
	console_say(s->state == BT_HOST_ADVERTISING ? "\n" : " (once advertising)\n");
}

static void bt_status_say(void)
{
	static const char *const states[] = { "off", "starting", "advertising", "connected",
					      "failed to sync" };
	struct bt_status s;
	bt_host_status(&s);
	console_say("bt: chip %s, host %s%s, %lu resets\n", bt_running() ? "up" : "off",
		    states[s.state], s.synced ? " (synced)" : "", s.resets);
	if (s.connected) {
		say_addr("peer ", s.peer, s.peer_type);
		console_say(
			"encrypted %u, authenticated %u, bonded %u, interval %u x 1.25 ms, latency %u, timeout %u x 10 ms, "
			"mtu %u\n",
			s.encrypted, s.authenticated, s.bonded, s.interval, s.latency, s.timeout,
			s.mtu);
	}
	console_say("bonded peers %u, key store \"%s\"\n", s.bonds, s.store);
	for (unsigned i = 0; i < s.bonds && i < ARRAY_SIZE(s.bond_addr); i++)
		say_addr("  ", s.bond_addr[i], s.bond_type[i]);
	console_say(
		"hci %lu commands, %lu events, acl %lu out, %lu in, %lu dropped, %lu tx errors\n",
		s.transport.commands, s.transport.events, s.transport.acl_out, s.transport.acl_in,
		s.transport.dropped, s.transport.tx_errors);
	if (s.next_ms != UINT32_MAX)
		console_say("next host timer in %lu ms\n", s.next_ms);
	if (!s.connected)
		bt_adv_say(&s);
}

static void cmd_bt(const char *args)
{
	uint8_t addr[6];
	bool have_addr = false;
	struct bt_info info;
	if (!strcmp(args, "status")) {
		bt_status_say();
		return;
	}
	if (!strncmp(args, "params", 6) && (!args[6] || args[6] == ' ')) {
		struct bt_params p;
		const char *a = console_skip_spaces(args + 6);
		uint32_t v[4];
		if (!strcmp(a, "off")) {
			memset(&p, 0, sizeof p);
			bt_host_params(&p);
		} else if (*a) {
			bool ok = true;
			for (unsigned i = 0; i < 4 && ok; i++)
				ok = console_parse_num(&a, 10, &v[i]) && v[i] <= 0xffff;
			/* The ranges of the Bluetooth spec, and a timeout longer than
			 * two of the longest gaps latency allows. */
			if (!ok || v[0] < 6 || v[0] > v[1] || v[1] > 3200 || v[2] > 499 ||
			    v[3] < 10 || v[3] > 3200 || v[3] * 4 <= (1 + v[2]) * v[1]) {
				console_say(
					"usage: bt params [<itvl_min> <itvl_max> <latency> <timeout> | off]\n"
					"  intervals 6-3200 x 1.25 ms, latency 0-499, timeout 10-3200 x 10 ms and over\n"
					"  2 x (1 + latency) x itvl_max\n");
				return;
			}
			p = (struct bt_params){ (uint16_t)v[0], (uint16_t)v[1], (uint16_t)v[2],
						(uint16_t)v[3] };
			bt_host_params(&p);
		}
		bt_host_get_params(&p);
		if (p.itvl_max)
			console_say(
				"bt: asks for interval %u-%u x 1.25 ms, latency %u, timeout %u x 10 ms\n",
				p.itvl_min, p.itvl_max, p.latency, p.timeout);
		else
			console_say("bt: asks for no connection parameters\n");
		return;
	}
	if (!strncmp(args, "adv", 3) && (!args[3] || args[3] == ' ')) {
		const char *a = console_skip_spaces(args + 3);
		uint32_t lo, hi;
		struct bt_status s;
		if (!strcmp(a, "auto")) {
			bt_host_adv(0, 0);
		} else if (*a) {
			if (!console_parse_num(&a, 10, &lo) || !console_parse_num(&a, 10, &hi) ||
			    *console_skip_spaces(a) || lo < 20 || lo > hi || hi > 10240) {
				console_say(
					"usage: bt adv [auto | <min_ms> <max_ms>], 20-10240 ms\n");
				return;
			}
			bt_host_adv((uint16_t)lo, (uint16_t)hi);
		}
		bt_host_status(&s);
		bt_adv_say(&s);
		return;
	}
	if (!strcmp(args, "forget")) {
		console_say(bt_store_clear() ? "bt: could not clear the bonds\n" :
					       "bt: bonds cleared\n");
		return;
	}
	if (!strcmp(args, "off")) {
		bt_host_stop();
		bt_stop();
		console_say("bt off\n");
		return;
	}
	if (*args) {
		if (!parse_bdaddr(args, addr)) {
			console_say(
				"usage: bt [off | status | forget | params ... | adv ... | <bd_addr>]\n");
			return;
		}
		have_addr = true;
		if (bt_addr_save(addr))
			console_say("bt: could not store the address\n");
	} else {
		have_addr = !bt_addr_get(addr);
	}
	bt_host_stop();
	if (bt_start(have_addr ? addr : NULL, &info)) {
		console_say("bt: %s failed (%d)\n", info.failed, info.status);
		return;
	}
	if (info.host_later) {
		console_say("bt: starting, bt status for more\n");
		return;
	}
	console_say("bt: up in %lu ms, patch %lu ms\n", info.total_ms, info.patch_ms);
	console_say("hci %u rev %04x, lmp %u subversion %04x, manufacturer %u\n", info.hci_version,
		    info.hci_revision, info.lmp_version, info.lmp_subversion, info.manufacturer);
	console_say("bd_addr %02x:%02x:%02x:%02x:%02x:%02x, name \"%s\", host wake %u\n",
		    info.bdaddr[0], info.bdaddr[1], info.bdaddr[2], info.bdaddr[3], info.bdaddr[4],
		    info.bdaddr[5], info.name, bt_host_wake());
	int ret = bt_host_start();
	if (ret)
		console_say("bt: host failed (%d)\n", ret);
	else
		console_say("bt: host starting, advertises once synced (bt status)\n");
}

#ifdef SOC_WCNSS
static void cmd_wcnss(const char *args)
{
	wcnss_command(console_skip_spaces(args), console_say);
}
#endif

const struct console_command bt_commands[] = {
	{ "bt", "[off | status | forget | params ... | adv ... | <bd_addr>]", cmd_bt },
#ifdef SOC_WCNSS
	{ "wcnss", "probe [keep] | hci | bt | stop | status", cmd_wcnss },
#endif
	{ 0 },
};
