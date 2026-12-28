/* Vibration patterns: a pattern is a list of on/off durations, played
 * from the main loop on the watch's motor driver (board->motor). */
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"

#define TICK_MS     20
#define TICK_GAP_MS 60

static bool ready, held, started, ticks = true, light;
static const uint16_t *pattern;
static unsigned steps, step;
static uint32_t step_t;

/* Held from the start, the driver starts when it is let go. */
bool haptics_init(void)
{
	if (held)
		return board->motor != NULL;
	started = true;
	ready = board->motor && board->motor->init();
	return ready;
}

void haptics_hold(bool hold)
{
	if (hold && pattern) {
		pattern = NULL;
		board->motor->set(false);
	}
	if (hold != held && started && board->motor && board->motor->lend) {
		bool answers = board->motor->lend(hold);
		if (!hold)
			ready = answers;
	}
	held = hold;
	if (!hold && !started && board->motor) {
		started = true;
		ready = board->motor->init();
	}
}

static void start(const uint16_t *on_off_ms, unsigned n, bool tick)
{
	if (!ready || held)
		return;
	if (pattern)
		board->motor->set(false);
	pattern = n ? on_off_ms : NULL;
	steps = n;
	step = 0;
	step_t = time_ms();
	if (!pattern)
		return;
	if (tick != light && board->motor->light) {
		board->motor->light(tick);
		light = tick;
	}
	board->motor->set(true);
}

void haptics_play(const uint16_t *on_off_ms, unsigned n)
{
	start(on_off_ms, n, false);
}

void haptics_poll(void)
{
	if (!pattern || time_ms() - step_t < pattern[step])
		return;
	step_t = time_ms();
	if (++step == steps) {
		pattern = NULL;
		board->motor->set(false);
		return;
	}
	board->motor->set(!(step & 1));
}

bool haptics_is_busy(void)
{
	return pattern != NULL;
}

uint32_t haptics_get_next_ms(void)
{
	return pattern ? ms_left(step_t, pattern[step], time_ms()) : UINT32_MAX;
}

void haptics_set_ticks(bool enabled)
{
	ticks = enabled;
}

void haptics_play_tick(void)
{
	static uint16_t tick[1];
	static uint32_t last_t;
	uint32_t now = time_ms();
	if (!ticks || pattern || now - last_t < TICK_GAP_MS)
		return;
	last_t = now;
	tick[0] = board->motor_pins.tick_ms ? board->motor_pins.tick_ms : TICK_MS;
	start(tick, 1, true);
}
