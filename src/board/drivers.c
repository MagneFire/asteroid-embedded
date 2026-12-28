/* The battery, touch, sensor hub, light sensor, hands and crown calls, passed to the watch's driver;
 * a watch without the part answers as if the chip were absent, so the
 * main loop skips it. Without a battery driver nothing touches the
 * charger, and the percentage is the gauge's own "not known yet". */
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "input/stroke.h"
#include "input/touch.h"
#include "sensors/floors.h"
#include "sensors/hub.h"
#include "sensors/service.h"

#define BATT(fn) (board->battery_driver && board->battery_driver->fn)
/* The calls that write to the charger, which a guessed watch might not
 * have wired the way its table says. */
#define BATT_SETUP(fn) (!board_assumed && BATT(fn))
#define TOUCH(fn)      (touch && touch->fn)
#define HUB(fn)        (board->hub && board->hub->fn)
#define LIGHT(fn)      (board->light && board->light->fn)
#define WEAR(fn)       (board->wear && board->wear->fn)

bool board_power_off_chips(void)
{
	const struct board_i2c *b = &board->chips_off.i2c;
	if (!board->chips_off.regs || i2c_init(b->bus, b->sda, b->scl, b->func, 400000))
		return false;
	for (const struct board_chip_off *c = board->chips_off.regs; c->addr; c++) {
		uint8_t value = c->set, old = 0;
		int ret = 0;
		if (c->clear != 0xff && !(ret = i2c_reg_read(b->bus, c->addr, c->reg, &old, 1)))
			value = (uint8_t)((old & ~c->clear) | c->set);
		if (!ret)
			ret = i2c_reg_write(b->bus, c->addr, c->reg, value);
		if (ret) {
			log_printf("board: chip %02x does not answer (%d)\n", c->addr, ret);
			continue;
		}
		log_printf("board: chip %02x off, reg %02x %02x -> %02x\n", c->addr, c->reg, old,
			   value);
		if (c->wait_ms)
			delay_ms(c->wait_ms);
		if (c->clear_irq != 0xff)
			i2c_reg_read(b->bus, c->addr, c->clear_irq, &old, 1);
	}
	return true;
}

void batt_init(void)
{
	if (BATT_SETUP(init))
		board->battery_driver->init();
}

void batt_poll(void)
{
	if (BATT_SETUP(poll))
		board->battery_driver->poll();
}

uint32_t batt_get_next_ms(void)
{
	return BATT(get_next_ms) ? board->battery_driver->get_next_ms() : UINT32_MAX;
}

uint32_t batt_get_percent(void)
{
	return BATT(get_percent) ? board->battery_driver->get_percent() : 50;
}

bool batt_is_charging(void)
{
	return BATT(is_charging) && board->battery_driver->is_charging();
}

bool batt_has_cable(void)
{
	return BATT(has_cable) && board->battery_driver->has_cable();
}

bool batt_is_on_usb(void)
{
	return BATT(is_on_usb) ? board->battery_driver->is_on_usb() : batt_has_cable();
}

void batt_cable_irq_init(void)
{
	if (BATT_SETUP(cable_irq_init))
		board->battery_driver->cable_irq_init();
}

void batt_set_asleep(bool asleep)
{
	if (BATT_SETUP(set_asleep))
		board->battery_driver->set_asleep(asleep);
}

bool batt_take_cable_irq(void)
{
	return BATT(take_cable_irq) && board->battery_driver->take_cable_irq();
}

uint32_t batt_read_mv(void)
{
	return BATT(read_mv) ? board->battery_driver->read_mv() : 0;
}

int32_t batt_read_ua(void)
{
	return BATT(read_ua) ? board->battery_driver->read_ua() : 0;
}

int32_t batt_take_avg_ua(void)
{
	return BATT(take_avg_ua) ? board->battery_driver->take_avg_ua() : 0;
}

bool batt_has_current_age(void)
{
	return BATT(get_ua_age_ms);
}

uint32_t batt_get_ua_age_ms(void)
{
	return BATT(get_ua_age_ms) ? board->battery_driver->get_ua_age_ms() : 0;
}

const char *batt_read_status(void)
{
	return BATT(read_status) ? board->battery_driver->read_status() : "no battery driver";
}

void light_init(void)
{
	if (!board_assumed && LIGHT(init))
		board->light->init();
}

void light_start(void)
{
	if (LIGHT(start))
		board->light->start();
}

void light_keep(bool powered)
{
	if (LIGHT(keep))
		board->light->keep(powered);
}

int32_t light_finish(void)
{
	return LIGHT(finish) ? board->light->finish() : -1;
}

void light_command(const char *args, say_fn say)
{
	if (LIGHT(command))
		board->light->command(args, say);
	else
		say("light: nothing to tell\n");
}

static const struct touch_driver *touch;
static bool lent;
static struct stroke stroke;

void touch_start_lent(void)
{
	lent = true;
}

bool touch_init(void)
{
	touch = board->touch;
	if (lent && TOUCH(lend)) {
		touch->lend(true);
		return true;
	}
	if (TOUCH(init) && touch->init())
		return true;
	touch = board->touch_alt;
	return TOUCH(init) && touch->init();
}

bool touch_poll(struct touch *event)
{
	return (TOUCH(poll) && touch->poll(event)) || stroke_next(&stroke, time_ms(), event);
}

void touch_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	if (!lent)
		stroke_start(&stroke, x0, y0, x1, y1, ms);
}

void touch_suspend(bool wakes)
{
	if (TOUCH(suspend))
		touch->suspend(wakes);
}

void touch_resume(void)
{
	if (TOUCH(resume))
		touch->resume();
}

void touch_lend(bool to_ap)
{
	if (!TOUCH(lend))
		return;
	touch->lend(to_ap);
	lent = to_ap;
	stroke.active = false;
}

uint32_t touch_get_next_ms(void)
{
	if (stroke.active)
		return 1;
	return TOUCH(get_next_ms) ? touch->get_next_ms() : UINT32_MAX;
}

void touch_stats(uint32_t *attentions, uint32_t *errors)
{
	if (TOUCH(stats))
		touch->stats(attentions, errors);
	else
		*attentions = *errors = 0;
}

bool hub_init(void)
{
	return HUB(init) && board->hub->init();
}

void hub_poll(void)
{
	if (HUB(poll))
		board->hub->poll();
	sensors_retry(time_ms());
}

int hub_send(const uint8_t *p, unsigned n)
{
	return HUB(send) ? board->hub->send(p, n) : -ENODEV;
}

void hub_set_time(void)
{
	if (HUB(set_time))
		board->hub->set_time();
}

uint32_t hub_get_steps(void)
{
	return HUB(get_steps) ? board->hub->get_steps() : HUB_NONE;
}

uint32_t hub_get_steps_today(void)
{
	return HUB(get_steps_today) ? board->hub->get_steps_today() : HUB_NONE;
}

void hub_flush_steps(void)
{
	if (HUB(flush_steps))
		board->hub->flush_steps();
}

bool hub_is_holding_steps(void)
{
	return HUB(is_holding_steps) && board->hub->is_holding_steps();
}

uint32_t hub_get_late_steps(void)
{
	return HUB(get_late_steps) ? board->hub->get_late_steps() : 0;
}

void hub_sync_steps_today(uint32_t steps)
{
	if (HUB(sync_steps_today))
		board->hub->sync_steps_today(steps);
}

bool hub_has_activity(void)
{
	return HUB(get_activity);
}

bool hub_get_activity(uint32_t activity[2])
{
	return HUB(get_activity) && board->hub->get_activity(activity);
}

bool hub_has_passive(void)
{
	return HUB(take_passive);
}

unsigned hub_take_passive(uint32_t *times, uint8_t *bpm, unsigned max)
{
	return HUB(take_passive) ? board->hub->take_passive(times, bpm, max) : 0;
}

void hub_set_profile(const struct hub_profile *profile)
{
	if (HUB(set_profile))
		board->hub->set_profile(profile);
}

bool hub_has_heart_rate(void)
{
	return board->heart_rate && (!HUB(has_heart_rate) || board->hub->has_heart_rate());
}

uint32_t hub_get_heart_rate(uint8_t *status, unsigned *readings)
{
	return HUB(get_heart_rate) ? board->hub->get_heart_rate(status, readings) : HUB_NONE;
}

static uint32_t tilts;

bool hub_take_tilt(void)
{
	bool tilted = HUB(take_tilt) && board->hub->take_tilt();
	tilts += tilted;
	return tilted;
}

uint32_t hub_get_tilts(void)
{
	return tilts;
}

bool hub_has_tilt_while_awake(void)
{
	return HUB(tilt_while_awake);
}

bool hub_has_accel(void)
{
	return HUB(take_accel);
}

bool hub_has_accel_asleep(void)
{
	return HUB(take_accel) && !board->hub->no_accel_asleep;
}

bool hub_take_accel(int16_t accel[3])
{
	return HUB(take_accel) && board->hub->take_accel(accel);
}

int hub_get_on_wrist(void)
{
	return HUB(get_on_wrist) ? board->hub->get_on_wrist() : -1;
}

int hub_get_heart_contact(void)
{
	return HUB(get_heart_contact) ? board->hub->get_heart_contact() : -1;
}

static bool wear_started;

bool wear_init(void)
{
	wear_started = !board_assumed && WEAR(init) && board->wear->init();
	return wear_started;
}

void wear_poll(void)
{
	if (wear_started && WEAR(poll))
		board->wear->poll();
}

void wear_set_enabled(bool enabled)
{
	if (wear_started && WEAR(set_enabled))
		board->wear->set_enabled(enabled);
	if (HUB(wear_set_enabled))
		board->hub->wear_set_enabled(enabled);
}

bool wear_is_present(void)
{
	return wear_started;
}

int wear_get_on_wrist(void)
{
	int worn = wear_started && WEAR(get_on_wrist) ? board->wear->get_on_wrist() : -1;
	return worn >= 0 ? worn : hub_get_on_wrist();
}

uint32_t wear_get_next_ms(void)
{
	return wear_started && WEAR(get_next_ms) ? board->wear->get_next_ms() : UINT32_MAX;
}

void wear_status(say_fn say)
{
	if (wear_started && WEAR(status))
		board->wear->status(say);
	else
		say("wear: no sensor, hub says %d\n", hub_get_on_wrist());
}

bool hub_has_gps(void)
{
	return HUB(take_fixes);
}

unsigned hub_take_fixes(struct hub_fix *fixes, unsigned max)
{
	return HUB(take_fixes) ? board->hub->take_fixes(fixes, max) : 0;
}

bool hub_has_compass(void)
{
	return HUB(get_heading);
}

void hub_compass_set_enabled(bool enabled)
{
	if (HUB(compass_set_enabled))
		board->hub->compass_set_enabled(enabled);
}

int hub_get_heading(float *degrees)
{
	return HUB(get_heading) ? board->hub->get_heading(degrees) : -1;
}

bool hub_has_pressure(void)
{
	return HUB(take_pressure) || HUB(take_climbs);
}

bool hub_has_climbs(void)
{
	return HUB(take_climbs);
}

bool hub_pressure_start(void)
{
	return HUB(pressure_start) && board->hub->pressure_start();
}

bool hub_take_pressure(int32_t *pressure)
{
	return HUB(take_pressure) && board->hub->take_pressure(pressure);
}

unsigned hub_take_climbs(struct hub_climb *climbs, unsigned max)
{
	return HUB(take_climbs) ? board->hub->take_climbs(climbs, max) : 0;
}

bool hub_is_walking(void)
{
	return HUB(is_walking) && board->hub->is_walking();
}

bool hub_can_power_collapse(void)
{
	return !HUB(can_power_collapse) || board->hub->can_power_collapse();
}

int hub_raw(uint8_t bank, uint8_t offset, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return HUB(raw) ? board->hub->raw(bank, offset, w, wn, r, rn) : -ENODEV;
}

int hub_power_management(bool on)
{
	return HUB(power_management) ? board->hub->power_management(on) : -ENODEV;
}

void hub_power_down(bool down)
{
	if (HUB(power_down))
		board->hub->power_down(down);
}

void hub_power_collapse(bool down)
{
	if (HUB(power_collapse))
		board->hub->power_collapse(down);
}

void hub_device_changed(struct device_state now)
{
	static struct device_state told = { .awake = true, .screen = DEVICE_SCREEN_ON };
	static bool first = true;
	if (!first && now.awake == told.awake && now.screen == told.screen &&
	    now.wrist == told.wrist && now.lent == told.lent)
		return;
	struct device_state was = told;
	told = now;
	first = false;
	if (HUB(device_changed))
		board->hub->device_changed(now, was);
}

int hub_option(const char *name, uint32_t v)
{
	return HUB(option) ? board->hub->option(name, v) : -ENODEV;
}

bool hub_has_timepiece(void)
{
	return HUB(show_timepiece);
}

bool hub_has_screen(void)
{
	return HUB(own_display);
}

unsigned hub_take_heart_log(uint32_t *times, uint8_t *bpm, unsigned max)
{
	return HUB(take_heart_log) ? board->hub->take_heart_log(times, bpm, max) : 0;
}

void hub_workout(bool running, uint32_t seconds, uint32_t distance_m, uint32_t kcal)
{
	if (HUB(workout))
		board->hub->workout(running, seconds, distance_m, kcal);
}

bool hub_show_timepiece(void)
{
	return HUB(show_timepiece) && board->hub->show_timepiece();
}

void hub_power_off(void)
{
	if (HUB(power_off))
		board->hub->power_off();
}

int hub_set_mode(unsigned code)
{
	return HUB(set_mode) ? board->hub->set_mode(code) : -ENODEV;
}

void hub_status(say_fn say)
{
	if (HUB(status))
		board->hub->status(say);
	else
		say("hub: no driver on this watch\n");
	if (hub_has_pressure())
		floors_status(say);
}

#define HANDS(fn) (board->hands && board->hands->fn)

bool hands_init(void)
{
	return HANDS(init) && board->hands->init();
}

void hands_set_time(void)
{
	if (HANDS(set_time))
		board->hands->set_time();
}

void hands_aside(bool aside)
{
	if (HANDS(aside))
		board->hands->aside(aside);
}

void hands_status(say_fn say)
{
	if (HANDS(status))
		board->hands->status(say);
}

void hands_move(uint8_t minute, uint8_t hour, uint8_t opts)
{
	if (HANDS(move))
		board->hands->move(minute, hour, opts);
}

void hands_move_one(uint8_t hand, uint8_t pos, uint8_t opts)
{
	if (HANDS(move_one))
		board->hands->move_one(hand, pos, opts);
}

void hands_calibrate(uint8_t hand, bool ccw, uint8_t steps)
{
	if (HANDS(calibrate))
		board->hands->calibrate(hand, ccw, steps);
}

#define CROWN(fn) (board->crown && board->crown->fn)

bool crown_init(void)
{
	return CROWN(init) && board->crown->init();
}

int32_t crown_poll(void)
{
	return CROWN(poll) ? board->crown->poll() : 0;
}

void crown_set_asleep(bool asleep)
{
	if (CROWN(set_asleep))
		board->crown->set_asleep(asleep);
}

void crown_stats(uint32_t *irqs, uint32_t *errors)
{
	*irqs = *errors = 0;
	if (CROWN(stats))
		board->crown->stats(irqs, errors);
}
