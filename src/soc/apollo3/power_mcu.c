/* The keys and the battery as a microcontroller sees them. The keys are
 * GPIOs, low while pressed. The battery is only its voltage on the ADC:
 * the charger and the gauge belong to the application processor's PMIC,
 * so the charge is read off a Li-ion resting voltage curve, averaged over
 * the last readings, and there is no charging state. A charge from the
 * application processor's gauge is used instead while it is recent. */
#include "asteroid.h"
#include "board/board.h"

#define KEY         (board->key_gpio[0])
#define KEY2        (board->key_gpio[1])
#define READ_MS     60000u
#define AVERAGE     4
#define AP_FRESH_MS (30u * 60 * 1000)

static volatile bool key_edge, key2_edge;
static volatile uint32_t key_edge_t;

static void key_irq(unsigned pin)
{
	key_edge_t = time_ms();
	key_edge = true;
}

static void key2_irq(unsigned pin)
{
	key2_edge = true;
}

bool power_key_is_down(void)
{
	return KEY && !gpio_get(KEY);
}

bool power_key2_is_down(void)
{
	return KEY2 && !gpio_get(KEY2);
}

const char *power_read_key_name(void)
{
	return NULL;
}

void power_key_irq_init(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(board->key_gpio); i++) {
		unsigned pin = board->key_gpio[i];
		if (!pin)
			continue;
		gpio_config(pin, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
		gpio_irq_config(pin, GPIO_IRQ_EDGE_FALLING, i ? key2_irq : key_irq);
		if (i == 0)
			gpio_irq_enable(pin);
	}
}

void power_key2_watch(bool on)
{
	if (!KEY2)
		return;
	if (on)
		gpio_irq_ack(KEY2);
	gpio_irq_set_enabled(KEY2, on);
	if (!on)
		key2_edge = false;
}

bool power_take_key2_irq(void)
{
	if (!key2_edge)
		return false;
	key2_edge = false;
	return true;
}

bool power_take_key_irq(uint32_t *edge_t)
{
	if (!key_edge)
		return false;
	key_edge = false;
	*edge_t = key_edge_t;
	return true;
}

static const struct {
	uint16_t voltage_mv;
	uint8_t percent;
} curve[] = {
	{ 3400, 0 },  { 3600, 5 },  { 3700, 15 }, { 3750, 25 }, { 3800, 40 },  { 3850, 50 },
	{ 3900, 60 }, { 3980, 70 }, { 4060, 80 }, { 4150, 90 }, { 4300, 100 },
};

static uint32_t mv_avg, readings[AVERAGE], last_read_t, ap_percent, ap_t;
static unsigned count;

static uint32_t calc_percent(uint32_t voltage_mv)
{
	if (voltage_mv <= curve[0].voltage_mv)
		return 0;
	for (unsigned i = 1; i < ARRAY_SIZE(curve); i++)
		if (voltage_mv < curve[i].voltage_mv)
			return curve[i - 1].percent +
			       (voltage_mv - curve[i - 1].voltage_mv) *
				       (curve[i].percent - curve[i - 1].percent) /
				       (curve[i].voltage_mv - curve[i - 1].voltage_mv);
	return 100;
}

static void read_now(void)
{
	uint32_t voltage_mv = adc_measure_battery_mv();
	last_read_t = time_ms() | 1;
	if (!voltage_mv)
		return;
	readings[count++ % AVERAGE] = voltage_mv;
	unsigned n = count < AVERAGE ? count : AVERAGE;
	uint32_t sum = 0;
	for (unsigned i = 0; i < n; i++)
		sum += readings[i];
	mv_avg = sum / n;
}

static void adc_init(void)
{
	read_now();
}

static void adc_poll(void)
{
	if (!last_read_t || time_ms() - last_read_t >= READ_MS)
		read_now();
}

static uint32_t adc_next_ms(void)
{
	return last_read_t ? ms_left(last_read_t, READ_MS, time_ms()) : 1;
}

static bool ap_fresh(void)
{
	return ap_t && time_ms() - ap_t < AP_FRESH_MS;
}

void battery_from_ap(unsigned percent)
{
	ap_percent = percent;
	ap_t = time_ms() | 1;
}

static uint32_t adc_percent(void)
{
	return ap_fresh() ? ap_percent : mv_avg ? calc_percent(mv_avg) : 50;
}

static bool always_false(void)
{
	return false;
}

static void nothing(void)
{
}

static uint32_t adc_mv(void)
{
	return mv_avg;
}

static int32_t no_current(void)
{
	return 0;
}

static const char *adc_status(void)
{
	return ap_fresh() ? "from the AP" : mv_avg ? "voltage only" : "no reading";
}

const struct battery_driver battery_adc = {
	.init = adc_init,
	.poll = adc_poll,
	.get_next_ms = adc_next_ms,
	.get_percent = adc_percent,
	.is_charging = always_false,
	.has_cable = always_false,
	.is_on_usb = always_false,
	.cable_irq_init = nothing,
	.take_cable_irq = always_false,
	.read_mv = adc_mv,
	.read_ua = no_current,
	.take_avg_ua = no_current,
	.read_status = adc_status,
};
