/* Whether the watch is worn, without any hardware, so it can be tested
 * on the host: asleep and still for idle_ms it is taken to be off the
 * wrist (idle), as it is once the hub's own sensor says so for
 * OFF_WRIST_HW_MS or, with the heart rate sensor finding no skin, still
 * for OFF_WRIST_NO_CONTACT_MS; still for deep_ms it is on a shelf
 * (deep). Any movement, step or use puts it back on the wrist; once the
 * sensor finds it off, a movement does not, but a step still does.
 * Found worn, it stays active until it has been still for deep_ms, and
 * then it is only idle: a damp desk can read as a wrist.
 *
 * Asleep on the charger it is off the wrist as well, whatever the
 * sensors find: idle at once and deep after OFF_WRIST_CHARGE_MS, but not
 * with a computer on the cable. */
#ifndef OFF_WRIST_H
#define OFF_WRIST_H
#include <stdint.h>
#include <stdbool.h>

#define OFF_WRIST_STILL_MS      (15 * 60 * 1000u)
#define OFF_WRIST_DEEP_MS       (4 * 3600 * 1000u)
#define OFF_WRIST_HW_MS         30000
#define OFF_WRIST_NO_CONTACT_MS (2 * 60 * 1000u)
#define OFF_WRIST_CHARGE_MS     (15 * 60 * 1000u)
/* A workout holds it active no longer than this: one that was never
 * stopped runs on through reboots. */
#define OFF_WRIST_WORKOUT_MS (4 * 3600 * 1000u)
/* A sample this far from the last one, in thousandths of its length,
 * is a movement: about 4 degrees of tilt, above what a watch lying
 * still reads. */
#define OFF_WRIST_MOVED_PM 70
/* Asleep, an accelerometer sample this often while something runs that
 * off the wrist would stop, or idle with nothing else to notice the
 * watch picked up; and one this long before it goes idle or deep. */
#define OFF_WRIST_PROBE_MS   (5 * 60 * 1000u)
#define OFF_WRIST_CONFIRM_MS 60000
/* A sample no older than this is not taken again for the next state,
 * which comes later than planned when the hub is asked for its steps. */
#define OFF_WRIST_RECENT_MS 90000
/* Idle no longer than this it may be the arm of someone asleep, which a
 * tilt does not notice: samples whatever else is on. */
#define OFF_WRIST_EARLY_MS (3600 * 1000u)
/* A hub that starts its accelerometer for the sample has none for the
 * first 150-200 ms (tetra's EM7180 at 10 Hz): the first look after that,
 * then one each retry until the probe gives up. */
#define OFF_WRIST_PROBE_FIRST_MS 200
#define OFF_WRIST_PROBE_RETRY_MS 100
#define OFF_WRIST_PROBE_WAIT_MS  400

/* A hub that holds steps back is asked for them this long before the
 * next state, which then waits as long for the answer. */
#define OFF_WRIST_STEPS_MS 10000

enum off_wrist_state {
	OFF_WRIST_AUTO = -1,
	OFF_WRIST_ACTIVE,
	OFF_WRIST_IDLE,
	OFF_WRIST_DEEP
};

struct off_wrist {
	enum off_wrist_state state;
	uint32_t still_since, steps, hw_since;
	/* What took it off the wrist, NULL while active. */
	const char *cause;
	uint32_t idle_since;
	bool have_ref, have_steps;
	/* The heart rate sensor found no skin; cleared by activity. hw_since
	 * is when the wear sensor's off reading counts from: a step starts
	 * it over. */
	bool no_contact;
	/* Set before each step: the hub holds steps back, no sensor tells a
	 * still watch from a worn one, a computer is on the cable, a workout
	 * runs. */
	bool steps_held, no_sensor, usb_host, workout;
	uint32_t workout_since;
	bool workout_over;
	/* On the charger, asleep and without a computer since charge_since. */
	bool charging;
	uint32_t charge_since;
	bool ask_steps, steps_asked;
	uint32_t steps_asked_t;
	/* -1 without a wear sensor, else whether it finds the watch worn. */
	int sensor_worn;
	/* The sample movement is measured from, the last one, and how far
	 * that was from it in thousandths. */
	int16_t ref[3], last[3];
	uint32_t moved_pm;
};

void off_wrist_init(struct off_wrist *state, uint32_t now);
/* On the charger only being awake brings it back, not activity. */
void off_wrist_activity(struct off_wrist *state, uint32_t now);
/* A movement or a tilt: activity unless the wear sensor finds it off. */
void off_wrist_motion(struct off_wrist *state, uint32_t now);
/* The wear sensor has found it off for OFF_WRIST_HW_MS. */
bool off_wrist_is_hw_off(const struct off_wrist *state, uint32_t now);
/* A step count; one that changed is activity. */
void off_wrist_steps(struct off_wrist *state, uint32_t steps, uint32_t now);
/* An accelerometer sample, at any scale; true if it moved. */
bool off_wrist_accel(struct off_wrist *state, const int16_t accel[3], uint32_t now);
/* The wear sensor: -1 unknown, 0 off the wrist, 1 on it. */
void off_wrist_hw(struct off_wrist *state, int on_wrist, uint32_t now);
/* The heart rate sensor found no skin under it, once: idle after
 * OFF_WRIST_NO_CONTACT_MS still, unless activity comes first. */
void off_wrist_no_contact(struct off_wrist *state, uint32_t now);

struct off_wrist_input {
	bool enabled, awake, charging;
	uint32_t idle_ms, deep_ms;
};

/* Awake, just off the charger or not enabled, the watch counts as worn
 * and the still time starts over. Leaving a state needs activity. */
enum off_wrist_state off_wrist_step(struct off_wrist *wrist, const struct off_wrist_input *input,
				    uint32_t now);
/* A workout holds it active, off the charger. */
bool off_wrist_is_held_by_workout(const struct off_wrist *state);
/* Whether the last step needs the steps the hub holds back, once. */
bool off_wrist_take_ask_steps(struct off_wrist *state) __attribute__((warn_unused_result));
/* The time until the next state, or until the hub has to be asked for
 * its steps, UINT32_MAX if none comes by itself. */
uint32_t off_wrist_get_next_ms(const struct off_wrist *wrist, const struct off_wrist_input *input,
			       uint32_t now);

/* Whether a wake for this cause means the watch is worn: not one for a
 * notification, an alarm or pairing, which come to a watch on a desk
 * too, nor for a tilt on the charger or while the wear sensor finds it
 * off. */
bool off_wrist_is_wake_worn(const struct off_wrist *state, const char *cause, uint32_t now);

/* When to take an accelerometer sample asleep, apart from the state. */
struct off_wrist_probe {
	enum off_wrist_state state;
	/* Asleep, enabled, with an accelerometer, off the charger, with the
	 * display not lent, the wear sensor not sure that it is off and no
	 * workout that holds it active. */
	bool allowed;
	/* The always-on face is up: a sample on its minute wake. */
	bool ambient;
	/* Something runs that off the wrist would stop. */
	bool timed;
	/* Idle with neither tilt nor a wear sensor to notice a pick-up. */
	bool sparse;
	uint32_t idle_ms;
	/* off_wrist_get_next_ms: until the next state. */
	uint32_t next_state_ms;
	/* The minute now and the last sample's minute and time. */
	uint32_t minute, last_minute, last;
};

bool off_wrist_probe_is_due(const struct off_wrist_probe *probe, uint32_t now);
/* The time until one is due, UINT32_MAX if none or on the minute wake. */
uint32_t off_wrist_probe_get_next_ms(const struct off_wrist_probe *probe, uint32_t now);
/* While a probe started at started waits for its sample: whether it
 * gives up now, and the time until it looks again. */
bool off_wrist_probe_is_expired(uint32_t started, uint32_t now);
uint32_t off_wrist_probe_get_wait_ms(uint32_t started, uint32_t now);
#endif
