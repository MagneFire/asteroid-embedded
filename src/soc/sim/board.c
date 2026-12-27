#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "console/console.h"
#include "input/stroke.h"
#include "input/touch.h"
#include "sensors/hub.h"
#include "power.h"
#include "sim.h"

static struct board sim_board = {
	.name = "sim",
	.compatible = "asteroid,sim",
	.heart_rate = true,
	.brightness_init = 60,
};

const struct board *board = &sim_board;
const char *board_detected_by = "the command line";
bool board_assumed;

const char *boot_args(void)
{
	return NULL;
}

void board_detect(uint32_t machtype, const void *fdt)
{
	log_printf("board: sim %ux%u%s\n", sim.width, sim.height, sim.round ? " round" : "");
}

static bool key_down, key_edge;
static uint32_t press_until, key_edge_ms;

void sim_key_power(bool down)
{
	if (down != key_down) {
		key_edge_ms = time_ms();
		key_edge = true;
	}
	key_down = down;
}

void sim_board_poll(void)
{
	if (press_until && (int32_t)(time_ms() - press_until) >= 0) {
		press_until = 0;
		sim_key_power(false);
		sim_wake();
	}
}

bool power_key_is_down(void)
{
	return key_down;
}

const char *power_key_name(void)
{
	return NULL;
}

void power_key_irq_init(void)
{
}

bool power_take_key_irq(uint32_t *edge_ms)
{
	if (!key_edge)
		return false;
	key_edge = false;
	*edge_ms = key_edge_ms;
	return true;
}

#define TOUCH_QUEUE 64
static struct touch queue[TOUCH_QUEUE];
static unsigned q_head, q_count;

static struct stroke fake;

static void push(enum touch_event e, int x, int y)
{
	struct touch t = { e, x, y, e != TOUCH_UP, time_ms() };
	if (q_count < TOUCH_QUEUE) {
		queue[(q_head + q_count++) % TOUCH_QUEUE] = t;
		return;
	}
	/* Full: the event takes the place of a last move, so that a down or
	 * an up is not lost. */
	struct touch *last = &queue[(q_head + q_count - 1) % TOUCH_QUEUE];
	if (last->event == TOUCH_MOVE)
		*last = t;
}

void sim_touch(int kind, int x, int y)
{
	push(kind, x, y);
}

static bool st_init(void)
{
	return true;
}

static void fake_poll(void)
{
	struct touch t;
	if (stroke_next(&fake, time_ms(), &t))
		push(t.event, t.x, t.y);
}

static bool st_poll(struct touch *t)
{
	if (fake.active && !q_count)
		fake_poll();
	if (!q_count)
		return false;
	*t = queue[q_head];
	q_head = (q_head + 1) % TOUCH_QUEUE;
	q_count--;
	return true;
}

static void st_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	stroke_start(&fake, x0, y0, x1, y1, ms);
}

static uint32_t st_next_ms(void)
{
	return fake.active || q_count ? 1 : UINT32_MAX;
}

static const struct touch_driver touch_sim = {
	.init = st_init,
	.poll = st_poll,
	.inject = st_inject,
	.next_ms = st_next_ms,
};

static int32_t crown_counts;

void sim_crown_turn(int counts)
{
	crown_counts += counts;
}

static bool sc_init(void)
{
	return true;
}

static int32_t sc_poll(void)
{
	int32_t c = crown_counts;
	crown_counts = 0;
	return c;
}

static const struct crown_driver crown_sim = { .init = sc_init, .poll = sc_poll };

bool sim_motor_on;

static bool sm_init(void)
{
	return true;
}

static void sm_set(bool on)
{
	sim_motor_on = on;
	sim_wake();
}

static const struct motor_driver motor_sim = { .init = sm_init, .set = sm_set };

static uint32_t percent = 80;
static bool cable, cable_edge;

static uint32_t sb_percent(void)
{
	return percent;
}

static bool sb_charging(void)
{
	return cable && percent < 100;
}

static bool sb_cable(void)
{
	return cable;
}

static bool sb_cable_irq(void)
{
	bool e = cable_edge;
	cable_edge = false;
	return e;
}

static uint32_t sb_mv(void)
{
	return 3500 + percent * 7;
}

static int32_t sb_ua(void)
{
	return cable ? 200000 : -5000;
}

static const char *sb_status(void)
{
	return cable ? (percent < 100 ? "charging" : "full") : "discharging";
}

static const struct battery_driver battery_sim = {
	.percent = sb_percent,
	.charging = sb_charging,
	.cable = sb_cable,
	.usb = sb_cable,
	.take_cable_irq = sb_cable_irq,
	.voltage_mv = sb_mv,
	.current_ua = sb_ua,
	.avg_ua = sb_ua,
	.status = sb_status,
};

static uint32_t steps, bpm = HUB_NONE, readings;
static bool tilt, hr_on;
static int on_wrist = 1;
static float heading;

static bool sh_init(void)
{
	return true;
}

static uint32_t sh_steps(void)
{
	return steps;
}

static bool sh_tilted(void)
{
	bool t = tilt;
	tilt = false;
	return t;
}

static void sh_heart_rate_set_enabled(bool enabled)
{
	hr_on = enabled;
	if (!enabled)
		readings = 0;
}

static bool set_on[SENSOR_N];

static bool sh_set_sensor(enum sensor s, bool on)
{
	set_on[s] = on;
	if (s == SENSOR_HEART)
		sh_heart_rate_set_enabled(on);
	return true;
}

static uint32_t sh_heart_rate(uint8_t *status, unsigned *n)
{
	if (status)
		*status = 3;
	if (n)
		*n = hr_on ? readings : 0;
	return hr_on ? bpm : HUB_NONE;
}

/* A little noise so that it does not look still on the wrist. */
static bool sh_accel(int16_t v[3])
{
	static uint32_t samples;
	int16_t wobble = on_wrist == 1 ? (int16_t)((samples++ * 37) % 60) - 30 : 0;
	v[0] = wobble;
	v[1] = 0;
	v[2] = 1000;
	return true;
}

static int sh_on_wrist(void)
{
	return on_wrist;
}

static int sh_heart_contact(void)
{
	return hr_on ? on_wrist : -1;
}

static int sh_heading(float *degrees)
{
	*degrees = heading;
	return 3;
}

static struct device_state told;
static uint32_t deliveries;

static void sh_device_changed(struct device_state now, struct device_state was)
{
	told = now;
	deliveries++;
}

static void sh_status(say_fn say)
{
	say("hub: sim, %lu steps, %s, heart rate %s\n", steps,
	    on_wrist ? "on the wrist" : "off the wrist", hr_on ? "on" : "off");
}

static const struct hub_driver hub_sim = {
	.init = sh_init,
	.steps = sh_steps,
	.tilted = sh_tilted,
	.set_sensor = sh_set_sensor,
	.heart_rate = sh_heart_rate,
	.accel = sh_accel,
	.on_wrist = sh_on_wrist,
	.heart_contact = sh_heart_contact,
	.heading = sh_heading,
	.status = sh_status,
	.device_changed = sh_device_changed,
};

static int32_t sl_finish(void)
{
	return 300;
}

static const struct light_driver light_sim = { .finish = sl_finish };

void sim_command(const char *args, say_fn say)
{
	const char *p = args;
	long v;
	if (console_parse_word(&p, "charger")) {
		bool on = console_parse_word(&p, "on");
		if (on != cable) {
			cable = on;
			cable_edge = true;
		}
	} else if (console_parse_word(&p, "raise")) {
		tilt = true;
	} else if (console_parse_word(&p, "wrist")) {
		on_wrist = console_parse_word(&p, "on");
	} else if (console_parse_word(&p, "steps")) {
		steps += (uint32_t)strtoul(p, NULL, 10);
	} else if (console_parse_word(&p, "hr")) {
		v = strtol(p, NULL, 10);
		bpm = v > 0 ? (uint32_t)v : HUB_NONE;
		readings++;
	} else if (console_parse_word(&p, "battery")) {
		v = strtol(p, NULL, 10);
		percent = v < 1 ? 1 : v > 100 ? 100 : (uint32_t)v;
	} else if (console_parse_word(&p, "heading")) {
		heading = fmodf((float)strtol(p, NULL, 10), 360.0f);
	} else if (console_parse_word(&p, "key")) {
		if (console_parse_word(&p, "press")) {
			sim_key_power(true);
			press_until = time_ms() + 150;
		} else {
			sim_key_power(console_parse_word(&p, "down"));
		}
	} else if (console_parse_word(&p, "crown")) {
		crown_counts += (int32_t)strtol(p, NULL, 10);
	} else if (console_parse_word(&p, "state")) {
		say("state: awake %d screen %u wrist %u lent %d, %lu deliveries\n", told.awake,
		    told.screen, told.wrist, told.lent, deliveries);
		say("sensors: tilt %d accel %d heart %d\n", set_on[SENSOR_TILT],
		    set_on[SENSOR_ACCEL], set_on[SENSOR_HEART]);
		bool lit, dim;
		unsigned brightness;
		sim_panel(&lit, &dim, &brightness);
		say("panel: on %d brightness %u\n", lit, brightness);
		return;
	} else {
		say("usage: sim " SIM_USAGE "\n");
		return;
	}
	sim_wake();
	say("sim: %lu steps, %s, %s the wrist, battery %lu %%, heart rate %lu\n", steps,
	    cable ? "charger in" : "charger out", on_wrist ? "on" : "off", percent,
	    bpm == HUB_NONE ? 0 : bpm);
}

void sim_board_setup(void)
{
	sim_board.panel.width = (uint16_t)sim.width;
	sim_board.panel.height = (uint16_t)sim.height;
	sim_board.panel.refresh_hz = 60;
	sim_board.panel.round = sim.round;
	sim_board.touch = &touch_sim;
	sim_board.hub = &hub_sim;
	sim_board.crown = &crown_sim;
	sim_board.motor = &motor_sim;
	sim_board.light = &light_sim;
	sim_board.battery_driver = &battery_sim;
}
