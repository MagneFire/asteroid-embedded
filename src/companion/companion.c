/* The mode, the last one before it and the zone are kept in the store.
 * The normal mode takes effect once the AP has its 377. The AP lets go
 * of the panel right after it sent a 375 or 374, without waiting for
 * an answer: those take effect at once, and only the 374 gets a 377,
 * as with the vendor's firmware. The panel comes back TAKE_DELAY_MS
 * after a mode change, or after the time in the store's ap.take, and
 * its picture fades in over FADE_IN_MS, or over ap.fade: both are
 * milliseconds as decimal text, for trying times on the watch. The
 * store is only written while the link has been quiet for a while, as
 * a flash write masks interrupts for longer than the AP's handshakes
 * allow. The RTC keeps local time, so the AP's Unix time is moved by
 * its zone. The AP's clock can be far off, so its time is only taken
 * while the AP set the clock last or nothing has; its zone is always
 * taken. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "display/display.h"
#include "input/touch.h"
#include "sensors/hub.h"
#include "storage/storage.h"
#include "power.h"
#include "actions.h"
#include "events.h"
#include "log.h"
#include "ui/ui.h"
#include "companion/companion.h"
#include "companion/link.h"
#include "companion/proto.h"
#include "companion/sensors.h"
#include "companion/wire.h"

#define KV_MODE    "ap.mode"
#define KEPT_MAGIC 0x4d4f4431u /* "MOD1" */
#define KV_ZONE    "ap.zone"
#define KV_TAKE    "ap.take"
#define KV_FADE    "ap.fade"
/* The power off mode as a 374 leaves it, stored apart from the one a
 * watch on its own runs in. */
#define STORED_OFF 3
#define REPLY_MAX  64
/* The AP lets go of the panel only after it sent the 375. */
#define TAKE_DELAY_MS 300
/* The AP's panel driver sleeps 96 ms in its own power down. */
#define TAKE_MIN_MS    200
#define TAKE_MAX_MS    10000
#define FADE_IN_MS     400
#define FADE_MAX_MS    2000
#define STORE_QUIET_MS 3000
/* From a 373 until the AP's 384 at the latest. */
#define BURST_MS 10000
/* The power key held this long while the AP has the panel takes it
 * back, for an AP that is not there to give it back. */
#define ESCAPE_MS 5000
/* The boot loader resets the MCU about 0.2 s after its ask. */
#define LK_RESET_MS 1000
/* The vendor's times for holding the lower key with the AP off. */
#define HOLD_HINT_MS  2000
#define HOLD_COUNT_MS 3000
#define HOLD_BOOT_MS  6000
#define HOLD_POLL_MS  50
/* The boot loader still asks for a while after the key is released. */
#define HOLD_TELL_MS  3000
#define HOLD_AFTER_MS 5000

enum {
	HOLD_HINT = 4,
	HOLD_BLACK
};

static bool ready, boot_lent, pin_reset, chips_on, ap_has_panel, want_ap, switching, save_mode,
	save_zone;
/* Powered off by the AP: nobody has the panel and the watch stays dark
 * until the AP comes back. */
static bool off;
static bool replying, reporting, burst, key_held, lk_wait, ap_off_shown;
static unsigned mode = PROTO_MODE_POWER_OFF, last_mode = PROTO_MODE_POWER_OFF, reboot_reason;
/* The mode a 377 queued or under way makes take effect once the AP has
 * it, or -1. */
static int reply_to = -1, sending_to = -1;
static int32_t zone_min;
static uint32_t take_t, burst_t, key_held_t, lk_t;
/* hold_t is the press while the key is held, the release after that. */
static bool hold_watched, holding, hold_boot, hold_told, hold_after, hold_refused;
static uint32_t hold_t;
static int hold_shown;
static uint32_t take_ms = TAKE_DELAY_MS;
/* From a take until its first picture, for the event that times it. */
static bool face_wait;
static uint32_t asked_t, taken_t, face_frames;
static uint8_t reply_buf[REPLY_MAX], report_buf[LINK_SEND_MAX];
static unsigned reply_len;
static int battery = -1;

#ifdef HOST_TEST
#define KEPT
#else
#define KEPT __attribute__((section(".kept")))
#endif

/* The mode before it is in the store, for a reset in between. */
static struct {
	uint32_t magic;
	uint8_t mode, last;
	uint16_t check;
} kept KEPT;

static uint16_t kept_check(void)
{
	return (uint16_t)~(kept.mode | kept.last << 8);
}

static uint8_t stored_mode(void)
{
	return off ? STORED_OFF : (uint8_t)mode;
}

static void take_stored(uint8_t m)
{
	off = m == STORED_OFF;
	mode = off ? PROTO_MODE_POWER_OFF : m;
}

static void keep_mode(void)
{
	kept.mode = stored_mode();
	kept.last = (uint8_t)last_mode;
	kept.check = kept_check();
	kept.magic = KEPT_MAGIC;
}

static struct {
	uint32_t messages, work_modes, battery, boot, other, sensors, batch, unknown, bad,
		replies_lost, replies_failed, escapes, lk_lends;
} count;

static const char *const mode_names[] = { "normal", "wristband", "power off" };

/* Stock's lines around a handover besides the panel's and the touch
 * controller's: own_gpio low takes touch and haptics off our side, and
 * release_gpio is let go of, or held high after the AP's reset as
 * stock does. Taken back, both go high first, so the chips are there
 * when their drivers start again. */
static void lend_lines(bool to_ap, bool hold_release)
{
	const uint8_t own = board->ap_link.own_gpio, rel = board->ap_link.release_gpio;
	if (to_ap) {
		if (own) {
			gpio_set(own, 0);
			gpio_config(own, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		}
		if (rel && hold_release) {
			gpio_set(rel, 1);
			gpio_config(rel, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		} else if (rel)
			gpio_config(rel, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
		return;
	}
	for (unsigned i = 0; i < 2; i++) {
		unsigned pad = i ? rel : own;
		if (pad) {
			gpio_set(pad, 1);
			gpio_config(pad, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		}
	}
	delay_ms(5);
}

bool companion_boot(void)
{
	if (!board->ap_link.up_int)
		return false;
	uint8_t m;
	if (kv_get(KV_MODE, &m, 1) == 1 && m <= STORED_OFF) {
		take_stored(m);
		last_mode = mode;
	}
	int32_t z;
	if (kv_get(KV_ZONE, &z, sizeof z) == (int)sizeof z)
		zone_min = z;
	uint32_t reset_status = reset_get_status();
	reboot_reason = proto_reboot_reason(reset_status,
					    log_get_previous_record() != NULL || fault_has_kept());
	pin_reset = proto_is_pin_reset(reset_status);
	if (pin_reset) {
		save_mode = mode != PROTO_MODE_NORMAL || off;
		last_mode = mode;
		mode = PROTO_MODE_NORMAL;
		off = false;
	} else if (!proto_is_power_up(reset_status) && kept.magic == KEPT_MAGIC &&
		   kept.check == kept_check() && kept.mode <= STORED_OFF &&
		   kept.last <= PROTO_MODE_POWER_OFF) {
		save_mode = kept.mode != stored_mode();
		take_stored(kept.mode);
		last_mode = kept.last;
	}
	keep_mode();
	boot_lent = off ||
		    (mode == PROTO_MODE_NORMAL && (pin_reset || !proto_is_power_up(reset_status)));
	if (boot_lent) {
		chips_on = true;
		display_start_lent();
		touch_start_lent();
		haptics_hold(true);
		lend_lines(true, pin_reset);
	}
	return boot_lent;
}

void companion_init(void)
{
	if (!board->ap_link.up_int)
		return;
	link_init();
	sns_start(boot_lent && !off);
	ready = true;
	if (boot_lent) {
		ap_has_panel = want_ap = true;
		power_lend_display(true);
		action_bluetooth_lend(true, time_ms());
		if (off) {
			hub_power_down(true);
			log_printf("companion: powered off by the AP, the watch stays dark\n");
		} else
			log_printf(
				pin_reset ?
					"companion: reset by the AP, it keeps the panel\n" :
					"companion: normal mode before the reset, the AP keeps the panel\n");
	}
}

static void set_time(const struct proto_time *t)
{
	if (!t->time)
		return;
	if (t->zone_min != zone_min) {
		zone_min = t->zone_min;
		save_zone = true;
	}
	if (rtc_is_valid() && !rtc_is_from_ap()) {
		log_printf("companion: time %ld from the AP left alone, zone %ld min\n",
			   (long)t->time, (long)zone_min);
		return;
	}
	rtc_write_from_ap((uint32_t)(t->time + zone_min * 60));
	hub_set_time();
	hands_set_time();
	log_printf("companion: time %ld from the AP, zone %ld min\n", (long)t->time,
		   (long)zone_min);
}

static bool reply(uint16_t chan, unsigned now_mode, unsigned before)
{
	struct proto_reply r = { .mode = now_mode,
				 .last_mode = before,
				 .reboot = reboot_reason,
				 .time = { 0, zone_min },
				 .ae_proto = PROTO_AE_VERSION };
	memcpy(r.build, build_id, strnlen(build_id, sizeof r.build - 1));
	if (rtc_is_valid())
		r.time.time = (int32_t)(rtc_read() - (uint32_t)(zone_min * 60));
	uint8_t body[REPLY_MAX - 8];
	int n = proto_reply_put(body, sizeof body, &r);
	if (reply_len)
		count.replies_lost++;
	reply_to = -1;
	reply_len = n >= 0 ? wire_wrap(reply_buf, sizeof reply_buf, wire_reply_chan(chan),
				       PROTO_REPLY, body, (unsigned)n) :
			     0;
	return reply_len != 0;
}

static uint32_t stored_ms(const char *key, uint32_t unset, uint32_t min, uint32_t max)
{
	char text[8];
	int n = kv_get(key, text, sizeof text);
	if (n <= 0 || n > (int)sizeof text)
		return unset;
	uint32_t ms = 0;
	for (int i = 0; i < n; i++) {
		if (text[i] < '0' || text[i] > '9')
			return unset;
		ms = ms * 10 + (uint32_t)(text[i] - '0');
	}
	return ms < min ? min : ms > max ? max : ms;
}

static void enter(unsigned to, uint32_t now);

/* A malformed message gets no 377, so the AP's retry and reset take
 * over. */
static void work_mode(const struct wire_msg *m, unsigned to, uint32_t now)
{
	unsigned field;
	struct proto_time t;
	count.work_modes++;
	if (!proto_work_mode(m->body, m->len, &field, &t)) {
		count.bad++;
		log_printf("companion: malformed %s mode message from the AP\n", mode_names[to]);
		return;
	}
	log_printf("companion: %s mode from the AP (field %u), was %s\n", mode_names[to], field,
		   mode_names[mode]);
	char what[48];
	snprintf(what, sizeof what, "%s mode from the AP, was %s", mode_names[to],
		 mode_names[mode]);
	events_note(what);
	set_time(&t);
	if (to == PROTO_MODE_NORMAL) {
		burst = true;
		burst_t = now;
		if (reply(m->chan, to, mode))
			reply_to = (int)to;
		return;
	}
	sending_to = -1;
	swdbox_ap_gone();
	if (to == PROTO_MODE_POWER_OFF)
		reply(m->chan, to, mode);
	else {
		reply_len = 0;
		reply_to = -1;
	}
	enter(to, now);
}

/* Only a 374 enters the power off mode here. */
static void enter(unsigned to, uint32_t now)
{
	bool was_off = off;
	off = to == PROTO_MODE_POWER_OFF;
	lk_wait = false;
	if (to != mode || off != was_off) {
		if (to != mode)
			last_mode = mode;
		mode = to;
		save_mode = true;
		keep_mode();
	}
	if (off != was_off)
		hub_power_down(off);
	if (off)
		sns_reset();
	want_ap = to == PROTO_MODE_NORMAL || off;
	switching = want_ap != ap_has_panel;
	take_t = now;
	if (!want_ap)
		take_ms = stored_ms(KV_TAKE, TAKE_DELAY_MS, TAKE_MIN_MS, TAKE_MAX_MS);
}

/* Channel 5's layout is not known. */
static void raw_data(const struct wire_msg *m)
{
	if (m->chan == WIRE_CHAN_SENSORS) {
		count.sensors++;
		if (!sns_command(m->body, m->len))
			count.bad++;
	} else if (m->chan == WIRE_CHAN_BATCH)
		count.batch++;
	else
		count.other++;
}

static void message(const uint8_t *p, unsigned n, uint32_t now)
{
	struct wire_msg m;
	count.messages++;
	if (!wire_unwrap(p, n, &m)) {
		count.bad++;
		log_printf("companion: %u bytes from the AP without an envelope\n", n);
		return;
	}
	if (!m.framework) {
		raw_data(&m);
		return;
	}
	int to = proto_mode_of(m.id);
	struct proto_time t;
	if (to >= 0)
		work_mode(&m, (unsigned)to, now);
	else if (m.id == PROTO_MODE_REQUEST) {
		count.other++;
		if (reply_to < 0)
			reply(m.chan, mode, last_mode);
	} else if (m.id == PROTO_BATTERY) {
		count.battery++;
		battery = proto_battery(m.body, m.len);
		if (battery >= 0)
			battery_from_ap((unsigned)battery);
		else
			count.bad++;
	} else if (m.id == PROTO_BOOT) {
		count.boot++;
		if (proto_boot(m.body, m.len, &t))
			set_time(&t);
		else
			count.bad++;
	} else if (m.id == PROTO_OOBE || m.id == PROTO_BOOT_ACK) {
		count.other++;
		if (m.id == PROTO_OOBE)
			burst = false;
	} else {
		count.unknown++;
		log_printf("companion: message %u on channel %u from the AP, %u bytes, not known\n",
			   m.id, m.chan, m.len);
	}
}

static void switch_panel(uint32_t now)
{
	switching = false;
	ap_has_panel = want_ap;
	action_bluetooth_lend(want_ap, now);
	if (want_ap) {
		sns_lend(true);
		haptics_hold(true);
		display_lend();
		touch_lend(true);
		lend_lines(true, false);
		power_lend_display(true);
	} else {
		lend_lines(false, false);
		if (chips_on) {
			chips_on = false;
			if (board_power_off_chips())
				iom_stop(board->chips_off.i2c.bus);
			sns_chips_off();
		}
		power_lend_display(false);
		display_reclaim();
		touch_lend(false);
		haptics_hold(false);
		sns_lend(false);
		power_fade_in(stored_ms(KV_FADE, FADE_IN_MS, 0, FADE_MAX_MS));
		power_wake("companion");
		face_wait = true;
		asked_t = take_t;
		taken_t = now;
		face_frames = display_get_frames();
	}
	log_printf(off ? "companion: powered off, nobody has the panel\n" :
			 "companion: the %s has the panel\n",
		   want_ap ? "AP" : "watch");
}

/* Power off is what a watch that never heard from the AP starts in, so
 * the next reset starts on its own too. Written at once: the release
 * of a key held this long reboots. */
static void escape(uint32_t now)
{
	count.escapes++;
	key_held = false;
	log_printf("companion: power key held, the watch takes the panel back\n");
	if (mode != PROTO_MODE_POWER_OFF) {
		last_mode = mode;
		mode = PROTO_MODE_POWER_OFF;
		keep_mode();
		uint8_t m = (uint8_t)mode;
		kv_set(KV_MODE, &m, 1);
		save_mode = false;
	}
	sns_reset();
	want_ap = false;
	switching = true;
	take_t = now;
	take_ms = 0;
}

/* The AP is booting: the panel goes now, the mode once it is clear that
 * no reset follows. */
static void lk_asked(uint32_t now)
{
	log_printf("companion: the AP's boot loader asks, the AP gets the panel\n");
	want_ap = true;
	switching = !ap_has_panel;
	lk_wait = true;
	lk_t = now;
}

static void device_key_poll(uint32_t now)
{
	if (off || !ap_has_panel || switching || !power_key_is_down())
		key_held = false;
	else if (!key_held) {
		key_held = true;
		key_held_t = now;
	} else if (now - key_held_t >= ESCAPE_MS)
		escape(now);
}

static int hold_stage(uint32_t now)
{
	uint32_t held_ms = now - hold_t;
	if (!holding)
		return hold_told && held_ms < HOLD_TELL_MS ? HOLD_HINT : 0;
	if (held_ms < HOLD_HINT_MS)
		return 0;
	if (held_ms < HOLD_COUNT_MS)
		return HOLD_HINT;
	return held_ms < HOLD_BOOT_MS ? 3 - (int)((held_ms - HOLD_COUNT_MS) / 1000) : HOLD_BLACK;
}

static void hold_end(void)
{
	holding = hold_boot = hold_told = hold_after = false;
	link_lk_key(LINK_LK_NONE);
}

/* The lower key is also the AP's power key: its interrupt is only on
 * with the AP off, or every press would wake the MCU. */
static void hold_poll(uint32_t now, bool ap_off)
{
	if (ap_off != hold_watched) {
		power_key2_watch(hold_watched = ap_off);
		hold_end();
	}
	bool pressed = power_take_key2_irq(), down = ap_off && power_key2_is_down();
	if (!down || pressed)
		hold_refused = false;
	if (down && !holding && !hold_refused && ios_is_host_up()) {
		hold_end();
		hold_refused = true;
		log_printf("companion: lower key ignored, the AP is on\n");
	}
	if (down && !holding && !hold_refused) {
		hold_end();
		holding = true;
		hold_t = now;
		link_lk_key(LINK_LK_WAIT);
	} else if (!down && holding) {
		holding = false;
		hold_after = true;
		hold_told = hold_shown && !hold_boot;
		hold_t = now;
		if (!hold_boot)
			link_lk_key(LINK_LK_CANCEL);
	}
	if (holding && !hold_boot && now - hold_t >= HOLD_BOOT_MS) {
		hold_boot = true;
		link_lk_key(LINK_LK_BOOT);
		log_printf("companion: lower key held, the boot loader may start the AP\n");
	}
	if (hold_after && now - hold_t >= HOLD_AFTER_MS)
		hold_end();
	if (ap_off && ((holding && !hold_boot) || pressed)) {
		if (power_is_awake())
			power_activity(now);
		else
			power_wake("lower key");
	}
	int stage = ap_off ? hold_stage(now) : 0;
	if (stage != hold_shown)
		ui_set_restart_hold(hold_shown = stage);
}

static bool link_idle(void)
{
	return !reply_len && !replying && !reporting && link_get_result() != LINK_PENDING;
}

/* up_int stays low while the AP may be off, or the boot loader stops
 * before it asks. */
static bool report_ok(void)
{
	return link_idle() && mode == PROTO_MODE_NORMAL;
}

static uint32_t store_wait_ms(uint32_t now)
{
	uint32_t wait = 0, quiet = link_get_quiet_ms();
	if (burst && now - burst_t < BURST_MS)
		wait = ms_left(burst_t, BURST_MS, now);
	if (quiet < STORE_QUIET_MS && STORE_QUIET_MS - quiet > wait)
		wait = STORE_QUIET_MS - quiet;
	return wait;
}

void companion_flush(void)
{
	if (save_mode) {
		uint8_t m = stored_mode();
		save_mode = false;
		kv_set(KV_MODE, &m, 1);
	}
	if (save_zone) {
		save_zone = false;
		kv_set(KV_ZONE, &zone_min, sizeof zone_min);
	}
}

uint32_t companion_get_store_wait_ms(void)
{
	return ready ? store_wait_ms(time_ms()) : 0;
}

bool companion_is_resting(void)
{
	return !link_is_busy();
}

void companion_poll(void)
{
	if (ready)
		link_poll();
}

/* What became of the 377 or report under way, before another one is
 * queued. */
static void replied(uint32_t now)
{
	if (reporting && link_get_result() != LINK_PENDING) {
		reporting = false;
		if (link_get_result() == LINK_SENT)
			sns_sent();
		else
			sns_unsent();
	}
	if (!replying || link_get_result() == LINK_PENDING)
		return;
	replying = false;
	if (sending_to < 0)
		return;
	if (link_get_result() == LINK_SENT)
		enter((unsigned)sending_to, now);
	else {
		count.replies_failed++;
		log_printf("companion: the AP did not take the 377, staying in %s mode\n",
			   mode_names[mode]);
	}
	sending_to = -1;
}

static void settle(uint32_t now)
{
	if (switching && (want_ap || now - take_t >= take_ms))
		switch_panel(now);
	if (face_wait && ap_has_panel)
		face_wait = false;
	if (face_wait && display_get_frames() != face_frames) {
		face_wait = false;
		power_fade_shown(now);
		char what[64];
		snprintf(what, sizeof what,
			 "face shown %lu ms after the take, asked %lu ms before it",
			 (unsigned long)(now - taken_t), (unsigned long)(taken_t - asked_t));
		log_printf("companion: %s\n", what);
		events_note(what);
	}
	if (lk_wait && now - lk_t >= LK_RESET_MS) {
		count.lk_lends++;
		log_printf("companion: no reset after the boot loader's ask, normal mode\n");
		events_note("no reset after the boot loader's ask, was wristband");
		enter(PROTO_MODE_NORMAL, now);
	}
	if ((save_mode || save_zone) && store_wait_ms(now) == 0)
		companion_flush();
}

void companion_pass(void)
{
	if (!ready)
		return;
	uint32_t now = time_ms();
	link_answer_lk(!ap_has_panel);
	link_poll();
	if (link_take_lk_request())
		lk_asked(now);
	uint8_t buf[WIRE_PAYLOAD_MAX];
	unsigned n;
	while ((n = link_recv(buf, sizeof buf)))
		message(buf, n, now);
	replied(now);
	if (reply_len && !replying && link_send(reply_buf, reply_len)) {
		replying = true;
		sending_to = reply_to;
		reply_len = 0;
		reply_to = -1;
		link_poll();
	}
	device_key_poll(now);
	/* A report is queued after these, so that reports do not keep
	 * them waiting. */
	settle(now);
	bool ap_off = mode == PROTO_MODE_WRISTBAND && !ap_has_panel;
	if (ap_off != ap_off_shown)
		ui_set_ap_off(ap_off_shown = ap_off);
	hold_poll(now, ap_off);
	sns_pass();
	if (report_ok() && sns_is_due() && (n = sns_report(report_buf, sizeof report_buf)) &&
	    link_send(report_buf, n)) {
		reporting = true;
		link_poll();
	}
}

static uint32_t sooner(uint32_t a, uint32_t b)
{
	return a < b ? a : b;
}

uint32_t companion_get_next_ms(void)
{
	if (!ready)
		return UINT32_MAX;
	uint32_t now = time_ms(), next = link_get_next_ms();
	if ((replying || reporting || reply_len) && link_get_result() != LINK_PENDING)
		return 0;
	if (switching && want_ap)
		return 0;
	if (switching)
		next = sooner(next, ms_left(take_t, take_ms, now));
	if (save_mode || save_zone)
		next = sooner(next, store_wait_ms(now));
	if (key_held)
		next = sooner(next, ms_left(key_held_t, ESCAPE_MS, now));
	if (lk_wait)
		next = sooner(next, ms_left(lk_t, LK_RESET_MS, now));
	if (holding)
		next = sooner(next, HOLD_POLL_MS);
	else if (hold_after) {
		next = sooner(next,
			      ms_left(hold_t, hold_shown ? HOLD_TELL_MS : HOLD_AFTER_MS, now));
	}
	return sooner(next, sns_get_next_ms(report_ok()));
}

bool companion_is_ap_normal(void)
{
	return mode == PROTO_MODE_NORMAL && !off;
}

bool companion_set_mode(const char *name)
{
	unsigned to;
	if (!strcmp(name, "normal"))
		to = PROTO_MODE_NORMAL;
	else if (!strcmp(name, "wristband"))
		to = PROTO_MODE_WRISTBAND;
	else
		return false;
	log_printf("companion: %s mode from the console, was %s\n", mode_names[to],
		   mode_names[mode]);
	enter(to, time_ms());
	return true;
}

void companion_status(say_fn say)
{
	if (!ready) {
		say("companion: no link on this watch\n");
		return;
	}
	say("companion: %s mode, %s before, %s has the panel%s, zone %ld min, reboot reason %u\n",
	    mode_names[mode], mode_names[last_mode],
	    off          ? "nobody" :
	    ap_has_panel ? "the AP" :
			   "the watch",
	    boot_lent ? " (kept at the start)" : "", (long)zone_min, reboot_reason);
	say("companion: %lu messages: %lu work mode, %lu battery (%d %%), %lu boot, %lu other, %lu sensor, %lu batch, "
	    "%lu unknown, %lu bad; %lu replies replaced, %lu not taken; %lu taken back with the key; %lu lent after "
	    "the boot loader without a reset\n",
	    count.messages, count.work_modes, count.battery, battery, count.boot, count.other,
	    count.sensors, count.batch, count.unknown, count.bad, count.replies_lost,
	    count.replies_failed, count.escapes, count.lk_lends);
	sns_status(say);
	link_status(say);
}
