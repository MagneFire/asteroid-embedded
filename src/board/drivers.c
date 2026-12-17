/* The battery, touch, sensor hub, light sensor, hands and crown calls, passed to the watch's driver;
 * a watch without the part answers as if the chip were absent, so the
 * main loop skips it. Without a battery driver nothing touches the
 * charger, and the percentage is the gauge's own "not known yet". */
#include "asteroid.h"
#include "input/touch.h"
#include "sensors/floors.h"
#include "sensors/hub.h"

#define BATT(fn) (board->battery_driver && board->battery_driver->fn)
/* The calls that write to the charger, which a guessed watch might not
 * have wired the way its table says. */
#define BATT_SETUP(fn) (!board_assumed && BATT(fn))
#define TOUCH(fn)      (touch && touch->fn)
#define HUB(fn)        (board->hub && board->hub->fn)
#define TILT_RETRY_MS  1000
#define LIGHT(fn)      (board->light && board->light->fn)
#define WEAR(fn)       (board->wear && board->wear->fn)

bool board_chips_off(void)
{
	const struct board_i2c *b = &board->chips_off.i2c;
	if (!board->chips_off.regs || i2c_init(b->bus, b->sda, b->scl, b->func, 400000))
		return false;
	for (const struct board_chip_off *c = board->chips_off.regs; c->addr; c++) {
		uint8_t w[2] = { c->reg, c->set }, v = 0;
		int r = 0;
		if (c->clear != 0xff && !(r = i2c_xfer(b->bus, c->addr, w, 1, &v, 1)))
			w[1] = (uint8_t)((v & ~c->clear) | c->set);
		if (!r)
			r = i2c_xfer(b->bus, c->addr, w, 2, NULL, 0);
		if (r) {
			log_printf("board: chip %02x does not answer (%d)\n", c->addr, r);
			continue;
		}
		log_printf("board: chip %02x off, reg %02x %02x -> %02x\n", c->addr, c->reg, v,
			   w[1]);
		if (c->wait_ms)
			delay_ms(c->wait_ms);
		if (c->clear_irq != 0xff)
			i2c_xfer(b->bus, c->addr, &c->clear_irq, 1, &v, 1);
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

uint32_t batt_next_ms(void)
{
	return BATT(next_ms) ? board->battery_driver->next_ms() : UINT32_MAX;
}

uint32_t batt_percent(void)
{
	return BATT(percent) ? board->battery_driver->percent() : 50;
}

bool batt_charging(void)
{
	return BATT(charging) && board->battery_driver->charging();
}

bool batt_cable(void)
{
	return BATT(cable) && board->battery_driver->cable();
}

bool batt_usb(void)
{
	return BATT(usb) ? board->battery_driver->usb() : batt_cable();
}

void batt_cable_irq_init(void)
{
	if (BATT_SETUP(cable_irq_init))
		board->battery_driver->cable_irq_init();
}

void batt_asleep(bool asleep)
{
	if (BATT_SETUP(asleep))
		board->battery_driver->asleep(asleep);
}

bool batt_cable_irq(void)
{
	return BATT(cable_irq) && board->battery_driver->cable_irq();
}

uint32_t batt_mv(void)
{
	return BATT(mv) ? board->battery_driver->mv() : 0;
}

int32_t batt_ua(void)
{
	return BATT(ua) ? board->battery_driver->ua() : 0;
}

int32_t batt_avg_ua(void)
{
	return BATT(avg_ua) ? board->battery_driver->avg_ua() : 0;
}

bool batt_ua_aged(void)
{
	return BATT(ua_age_ms);
}

uint32_t batt_ua_age_ms(void)
{
	return BATT(ua_age_ms) ? board->battery_driver->ua_age_ms() : 0;
}

const char *batt_status(void)
{
	return BATT(status) ? board->battery_driver->status() : "no battery driver";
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

void light_keep(bool on)
{
	if (LIGHT(keep))
		board->light->keep(on);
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
static bool start_lent;

void touch_start_lent(void)
{
	start_lent = true;
}

bool touch_init(void)
{
	touch = board->touch;
	if (start_lent && TOUCH(lend)) {
		touch->lend(true);
		return true;
	}
	if (TOUCH(init) && touch->init())
		return true;
	touch = board->touch_alt;
	return TOUCH(init) && touch->init();
}

bool touch_poll(struct touch *t)
{
	return TOUCH(poll) && touch->poll(t);
}

void touch_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	if (TOUCH(inject))
		touch->inject(x0, y0, x1, y1, ms);
}

void touch_sleep(bool on, bool wakes)
{
	if (TOUCH(sleep))
		touch->sleep(on, wakes);
}

void touch_lend(bool to_ap)
{
	if (TOUCH(lend))
		touch->lend(to_ap);
}

uint32_t touch_next_ms(void)
{
	return TOUCH(next_ms) ? touch->next_ms() : UINT32_MAX;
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

static bool tilt_own, tilt_shared, tilt_taken = true;
static uint32_t tilt_t;

static bool tilt_apply(void)
{
	tilt_t = time_ms();
	tilt_taken = !HUB(tilt_on) || board->hub->tilt_on(tilt_own || tilt_shared);
	return tilt_taken;
}

void hub_poll(void)
{
	if (HUB(poll))
		board->hub->poll();
	if (!tilt_taken && time_ms() - tilt_t >= TILT_RETRY_MS)
		tilt_apply();
}

int hub_send(const uint8_t *p, unsigned n)
{
	return HUB(send) ? board->hub->send(p, n) : -1;
}

void hub_set_time(void)
{
	if (HUB(set_time))
		board->hub->set_time();
}

uint32_t hub_steps(void)
{
	return HUB(steps) ? board->hub->steps() : HUB_NONE;
}

uint32_t hub_steps_today(void)
{
	return HUB(steps_today) ? board->hub->steps_today() : HUB_NONE;
}

void hub_flush_steps(void)
{
	if (HUB(flush_steps))
		board->hub->flush_steps();
}

void hub_sync_steps_today(uint32_t steps)
{
	if (HUB(sync_steps_today))
		board->hub->sync_steps_today(steps);
}

bool hub_measures_activity(void)
{
	return HUB(activity);
}

bool hub_activity(uint32_t v[2])
{
	return HUB(activity) && board->hub->activity(v);
}

bool hub_has_passive(void)
{
	return HUB(passive);
}

void hub_passive_on(bool on)
{
	if (HUB(passive_on))
		board->hub->passive_on(on);
}

unsigned hub_passive(uint32_t *t, uint8_t *bpm, unsigned max)
{
	return HUB(passive) ? board->hub->passive(t, bpm, max) : 0;
}

void hub_profile(const struct hub_profile *p)
{
	if (HUB(profile))
		board->hub->profile(p);
}

bool hub_has_heart_rate(void)
{
	return board->heart_rate && (!HUB(has_heart_rate) || board->hub->has_heart_rate());
}

void hub_heart_rate_on(bool on)
{
	if (HUB(heart_rate_on))
		board->hub->heart_rate_on(on);
}

uint32_t hub_heart_rate(uint8_t *status, unsigned *readings)
{
	return HUB(heart_rate) ? board->hub->heart_rate(status, readings) : HUB_NONE;
}

static uint32_t tilts;

bool hub_tilted(void)
{
	bool t = HUB(tilted) && board->hub->tilted();
	tilts += t;
	return t;
}

uint32_t hub_tilts(void)
{
	return tilts;
}

bool hub_tilt_on(bool on)
{
	tilt_own = on;
	return tilt_apply();
}

void hub_tilt_share(bool on)
{
	if (on != tilt_shared) {
		tilt_shared = on;
		tilt_apply();
	}
}

bool hub_tilt_while_awake(void)
{
	return HUB(tilt_while_awake);
}

static unsigned accel_users;

void hub_accel_hold(enum hub_accel_user user, bool on)
{
	accel_users = on ? accel_users | user : accel_users & ~(unsigned)user;
	if (HUB(accel_on))
		board->hub->accel_on(accel_users != 0);
}

void hub_accel_on(bool on)
{
	hub_accel_hold(HUB_ACCEL_OWN, on);
}

void hub_accel_share(bool on)
{
	hub_accel_hold(HUB_ACCEL_SHARE, on);
}

bool hub_has_accel(void)
{
	return HUB(accel);
}

bool hub_accel(int16_t v[3])
{
	return HUB(accel) && board->hub->accel(v);
}

int hub_on_wrist(void)
{
	return HUB(on_wrist) ? board->hub->on_wrist() : -1;
}

int hub_heart_contact(void)
{
	return HUB(heart_contact) ? board->hub->heart_contact() : -1;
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

void wear_enable(bool on)
{
	if (wear_started && WEAR(enable))
		board->wear->enable(on);
	if (HUB(wear_on))
		board->hub->wear_on(on);
}

bool wear_present(void)
{
	return wear_started;
}

int wear_on_wrist(void)
{
	int v = wear_started && WEAR(on_wrist) ? board->wear->on_wrist() : -1;
	return v >= 0 ? v : hub_on_wrist();
}

uint32_t wear_next_ms(void)
{
	return wear_started && WEAR(next_ms) ? board->wear->next_ms() : UINT32_MAX;
}

void wear_status(say_fn say)
{
	if (wear_started && WEAR(status))
		board->wear->status(say);
	else
		say("wear: no sensor, hub says %d\n", hub_on_wrist());
}

bool hub_has_compass(void)
{
	return HUB(heading);
}

void hub_compass_on(bool on)
{
	if (HUB(compass_on))
		board->hub->compass_on(on);
}

int hub_heading(float *degrees)
{
	return HUB(heading) ? board->hub->heading(degrees) : -1;
}

bool hub_has_pressure(void)
{
	return HUB(pressure) || HUB(climbs);
}

bool hub_has_climbs(void)
{
	return HUB(climbs);
}

bool hub_pressure_start(void)
{
	return HUB(pressure_start) && board->hub->pressure_start();
}

bool hub_pressure(int32_t *p)
{
	return HUB(pressure) && board->hub->pressure(p);
}

unsigned hub_climbs(struct hub_climb *c, unsigned max)
{
	return HUB(climbs) ? board->hub->climbs(c, max) : 0;
}

bool hub_walking(void)
{
	return HUB(walking) && board->hub->walking();
}

bool hub_can_sleep(void)
{
	return !HUB(can_sleep) || board->hub->can_sleep();
}

int hub_raw(uint8_t bank, uint8_t offset, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return HUB(raw) ? board->hub->raw(bank, offset, w, wn, r, rn) : -1;
}

int hub_power_management(bool on)
{
	return HUB(power_management) ? board->hub->power_management(on) : -1;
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
	return HUB(option) ? board->hub->option(name, v) : -1;
}

bool hub_has_timepiece(void)
{
	return HUB(timepiece);
}

bool hub_has_screen(void)
{
	return HUB(own_display);
}

unsigned hub_heart_log(uint32_t *t, uint8_t *bpm, unsigned max)
{
	return HUB(heart_log) ? board->hub->heart_log(t, bpm, max) : 0;
}

void hub_workout(bool running, uint32_t seconds, uint32_t distance_m, uint32_t kcal)
{
	if (HUB(workout))
		board->hub->workout(running, seconds, distance_m, kcal);
}

bool hub_timepiece(void)
{
	return HUB(timepiece) && board->hub->timepiece();
}

void hub_power_off(void)
{
	if (HUB(power_off))
		board->hub->power_off();
}

int hub_mode(unsigned code)
{
	return HUB(mode) ? board->hub->mode(code) : -1;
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

void hands_aside(bool on)
{
	if (HANDS(aside))
		board->hands->aside(on);
}

void hands_status(say_fn say)
{
	if (HANDS(status))
		board->hands->status(say);
}

void hands_move(uint8_t minute, uint8_t hour)
{
	if (HANDS(move))
		board->hands->move(minute, hour);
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

void crown_sleep(bool on)
{
	if (CROWN(sleep))
		board->crown->sleep(on);
}

void crown_stats(uint32_t *irqs, uint32_t *errors)
{
	*irqs = *errors = 0;
	if (CROWN(stats))
		board->crown->stats(irqs, errors);
}
