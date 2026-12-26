/* The decisions behind sleep and wake, without any hardware, so they can
 * be tested on the host. power.c carries them out. */
#ifndef POWER_POLICY_H
#define POWER_POLICY_H
#include <stdint.h>
#include <stdbool.h>
#include "brightness_policy.h"
#include "device_state.h"

#define SLEEP_AFTER_MS  10000
#define CHARGER_WAKE_MS 3000
#define PEEK_MS         5000
#define LOW_BATTERY_PCT 15
#define LOW_BATTERY_END 20

struct nightstand {
	bool was_usb, lost;
	uint32_t lost_t;
};

/* Whether the cable counts as attached, feeding in its state now. */
bool nightstand_step(struct nightstand *nightstand, bool usb, uint32_t now, uint32_t delay_ms);
/* The time until a removed cable stops counting. */
uint32_t nightstand_next_ms(const struct nightstand *nightstand, uint32_t now, uint32_t delay_ms);

#define CHARGER_AOD_MS (5 * 60 * 1000)

/* How long the always-on face has been up on the charger. */
struct charger_aod {
	bool was_cable, running, expired;
	uint32_t start_t;
};

/* Starts asleep on the cable. Once expired it stays so off the cable,
 * until the watch wakes or a cable is plugged in. UINT32_MAX is no limit. */
void charger_aod_step(struct charger_aod *limit, bool awake, bool cable, uint32_t now,
		      uint32_t limit_ms);
uint32_t charger_aod_next_ms(const struct charger_aod *limit, uint32_t now, uint32_t limit_ms);

struct power_policy {
	bool awake, sleep_request, wake_request, charger_wake, keep_awake, peeking, peek_light;
	uint32_t last_activity, peek_t;
};

enum power_step {
	POWER_STEP_NONE,
	POWER_STEP_SLEEP,
	POWER_STEP_WAKE
};

/* A cable plugged in shows the screen for CHARGER_WAKE_MS. */
void power_policy_charger(struct power_policy *policy, uint32_t now);
bool power_policy_cable(bool *plugged, bool irq, bool cable);
/* True once each time the watch goes on a charger. */
bool power_policy_attached(bool *was_attached, bool attached);
/* What to do this pass. The caller clears the requests afterwards. */
enum power_step power_policy_step(struct power_policy *policy, bool have_display, uint32_t now);
/* Which setting picks the always-on face; `suppressed` turns only the normal one off. */
bool power_policy_aod(bool nightstand, bool nightstand_aod, bool aod, bool suppressed);
/* Asleep, the always-on face, or with `light` a white screen behind the
 * hub's own display, for PEEK_MS; another peek starts it over. */
void power_policy_peek(struct power_policy *policy, uint32_t now, bool light);
bool power_policy_peeking(struct power_policy *policy, uint32_t now);
uint32_t power_policy_peek_next_ms(const struct power_policy *policy, uint32_t now);

bool power_policy_low_battery(bool *warned, uint32_t pct, bool charging);

enum screen_state {
	SCREEN_OFF,
	SCREEN_AMBIENT,
	SCREEN_LIT
};

/* Asleep, what the panel shows. */
enum screen_state power_policy_screen(bool aod, bool peeking, bool peek_light);
enum device_screen power_policy_device_screen(bool awake, enum screen_state want);

enum touch_use {
	TOUCH_USE,
	TOUCH_DROP,
	TOUCH_WAKE
};

/* What a touch does: asleep it may wake the watch, and that finger is
 * then kept from the UI until it lifts. */
enum touch_use power_policy_touch(bool *wake_touch, bool awake, bool tap_wakes, bool down, bool up);
/* Awake, the time until the screen goes off with no more activity. */
uint32_t power_policy_awake_next_ms(const struct power_policy *policy, bool have_display,
				    uint32_t now);
/* After waking: when the screen goes off again counts from `now`. */
void power_policy_woke(struct power_policy *policy, uint32_t now);

/* A pass on the sleep clock can take longer than a short press, so a
 * press may only show as its interrupt. The interrupt of a release that
 * was already seen comes before it or just after, however late it is
 * looked at. */
#define KEY_RELEASE_IRQ_MS 10
#define KEY_POLL_MS        50
#define KEY_REBOOT_MS      3000
#define KEY_UP_OLD_MS      (24u * 60 * 60 * 1000)
/* A bare pad with no debounce: a press within this of the last release
 * is the contacts bouncing. */
#define KEY_DEBOUNCE_MS 40

struct key_state {
	bool down, swallow, has_up;
	uint32_t down_t, seen_t;
	/* When the release was read, and when it happened as far as known. */
	uint32_t up_t, up_edge_t;
};

enum key_action {
	KEY_NONE,
	KEY_PRESS,
	KEY_REBOOT
};

/* One sample of the power key: returns KEY_REBOOT on release only if
 * the key was still seen held down at or past KEY_REBOOT_MS, not across
 * a sleep in which its release went unseen. Asleep, a press wakes at
 * once and its release is swallowed; awake, it acts on release.
 * `edge_ms` is when the interrupt came, `now` when `key` was read. */
enum key_action power_policy_key(struct key_state *state, bool key, bool irq, uint32_t edge_ms,
				 bool awake, uint32_t now);
/* Time until the next sample while the key is tracked down. */
uint32_t power_policy_key_next_ms(const struct key_state *state);
#endif
