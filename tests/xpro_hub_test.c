/* sawfish's hub driver against a played hub that answers every request,
 * for the Timepiece hand-over: the panel, the state and the hub's
 * interrupts after each answer to the watch mode request, and wrist
 * tilt open when the request arrives. */
#include <stdarg.h>
#include <string.h>
#include "board/board.h"
#include "sensors/hub.h"
#include "sensors/xpro_proto.h"
#include "display/display.h"
#include "storage/storage.h"
#include "power_policy.h"
#include "settings.h"
#include "check.h"

#define WAKE_MCU   49
#define MCU_WAKE   50
#define READ_SYNC  36
#define WRITE_SYNC 14
#define GESTURE    31
#define PINS       128

static const struct board test_board = {
	.hub = &hub_xpro,
	.hub_pins = { .spi = 4,
		      .gpio = 12,
		      .func = 1,
		      .wake_mcu = WAKE_MCU,
		      .mcu_wake = MCU_WAKE,
		      .read_sync = READ_SYNC,
		      .write_sync = WRITE_SYNC,
		      .reset = 99,
		      .boot0 = 41,
		      .sensor_power = 98,
		      .ap_status = 26,
		      .gesture = GESTURE },
};
const struct board *board = &test_board;

static uint64_t now_us;
static unsigned levels[PINS];
static bool irq_on[PINS];
static void (*irq_fn[PINS])(unsigned);

/* How the hub answers the watch mode request, and whether it takes
 * writes at all. */
static enum {
	ULPM_OK,
	ULPM_REFUSED,
	ULPM_SILENT,
	ULPM_BARE
} ulpm;

static bool deaf, refuse_tilt;
static bool tilt_open, tilt_at_ulpm;
static unsigned tilt_option;
static int tilt_setting = TILT_WAKE;
static unsigned ulpm_requests;
static unsigned flp_batches, flp_period, flp_activations, flp_deactivations;
static bool pressure_open;
static uint32_t pressure_period;
static unsigned pressure_opens;
static uint8_t queue[8][XPRO_FRAME];
static unsigned q_n;

static bool released;
static unsigned reclaims;
static char logged[2048];

uint32_t time_ms(void)
{
	return (uint32_t)(now_us / 1000);
}

uint32_t time_us(void)
{
	return (uint32_t)now_us++;
}

int setting_get(enum setting s)
{
	return s == SETTING_TILT ? tilt_setting : 0;
}

void delay_us(uint32_t us)
{
	now_us += us;
}

void delay_ms(uint32_t ms)
{
	now_us += (uint64_t)ms * 1000;
}

void log_printf(const char *fmt, ...)
{
	size_t n = strlen(logged);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(logged + n, sizeof logged - n, fmt, ap);
	va_end(ap);
}

uint32_t rtc_read(void)
{
	return 1764763200;
}

int storage_read_file(const char *part, const char *path, void *buf, uint32_t len)
{
	return -1;
}

void display_release(void)
{
	released = true;
}

void display_reclaim_from_mcu(void)
{
	released = false;
	reclaims++;
}

int spi_init(unsigned qup, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t hz)
{
	return 0;
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	irq_fn[n] = fn;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	irq_on[gpio] = enabled;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
}

unsigned gpio_get(unsigned n)
{
	return levels[n];
}

static void hub_raise(void)
{
	levels[MCU_WAKE] = 1;
	if (irq_on[MCU_WAKE] && irq_fn[MCU_WAKE])
		irq_fn[MCU_WAKE](MCU_WAKE);
}

/* The hub takes a write while the AP's wake line is up, and has a frame
 * for each one queued while its own wake line is up. */
void gpio_set(unsigned n, unsigned v)
{
	levels[n] = v;
	if (n == WAKE_MCU)
		levels[WRITE_SYNC] = v && !deaf;
	if (n == READ_SYNC && v)
		levels[MCU_WAKE] = 0;
	if (n == READ_SYNC && !v && q_n)
		hub_raise();
}

static void reply(uint8_t svc, uint8_t cmd, const uint8_t *data, unsigned n)
{
	uint8_t *f = queue[q_n++];
	uint8_t *b = f + XPRO_HEADER;
	unsigned k = 0;
	memset(f, 0, XPRO_FRAME);
	f[0] = XPRO_TO_AP;
	f[1] = XPRO_SOF;
	b[k++] = XPRO_SINGLE;
	b[k++] = svc;
	b[k++] = cmd;
	memcpy(b + k, data, n);
	k += n;
	f[2] = (uint8_t)(k >> 8);
	f[3] = (uint8_t)k;
	uint16_t c = xpro_crc16(f + 1, k + 3);
	b[k] = (uint8_t)(c >> 8);
	b[k + 1] = (uint8_t)c;
	hub_raise();
}

static void result(uint8_t svc, uint8_t cmd, uint32_t r)
{
	const uint8_t t[] = { XPRO_TAG_RESULT, 4, r >> 24, r >> 16, r >> 8, r };
	reply(svc, cmd, t, sizeof t);
}

int spi_xfer(unsigned qup, const uint8_t *tx, uint8_t *rx, unsigned n)
{
	if (!tx) {
		memset(rx, 0, n);
		if (q_n) {
			memcpy(rx, queue[0], XPRO_FRAME);
			memmove(queue[0], queue[1], --q_n * XPRO_FRAME);
		}
		return 0;
	}
	uint8_t svc = tx[XPRO_HEADER + 1], cmd = tx[XPRO_HEADER + 2];
	/* The container's sensor and, for an activation, its option. */
	const uint8_t *req = tx + XPRO_HEADER + 3;
	bool tilt = svc == XPRO_SVC_SENSOR && req[4] == XPRO_WRIST_TILT;
	if (svc == XPRO_SVC_SENSOR && req[4] == XPRO_FLP) {
		if (cmd == XPRO_SNS_BATCH) {
			flp_batches++;
			flp_period = (unsigned)req[10] << 24 | req[11] << 16 | req[12] << 8 |
				     req[13];
		}
		flp_activations += cmd == XPRO_SNS_ACTIVATE && flp_batches;
		flp_deactivations += cmd == XPRO_SNS_DEACTIVATE;
	}
	bool baro = svc == XPRO_SVC_SENSOR && req[4] == XPRO_PRESSURE;
	if (baro && cmd == XPRO_SNS_BATCH)
		pressure_period = (uint32_t)req[10] << 24 | (uint32_t)req[11] << 16 |
				  (uint32_t)req[12] << 8 | req[13];
	if (baro && cmd == XPRO_SNS_ACTIVATE) {
		pressure_open = true;
		pressure_opens++;
	}
	if (baro && cmd == XPRO_SNS_DEACTIVATE)
		pressure_open = false;
	if (svc == XPRO_SVC_DEVICE && cmd == XPRO_DEV_VERSION) {
		const uint8_t t[] = { XPRO_TAG_VERSION, 6, '3', '.', '1', '.', '5', '2' };
		reply(svc, cmd, t, sizeof t);
	} else if (tilt && cmd == XPRO_SNS_ACTIVATE) {
		tilt_open = !refuse_tilt;
		tilt_option = req[10];
		result(svc, cmd, refuse_tilt ? 100001 : XPRO_RESULT_OK);
	} else if (svc == XPRO_SVC_SENSOR && cmd == XPRO_SNS_SET_ULPM) {
		ulpm_requests++;
		tilt_at_ulpm = tilt_open;
		if (ulpm == ULPM_OK)
			result(svc, cmd, XPRO_RESULT_OK);
		else if (ulpm == ULPM_REFUSED)
			result(svc, cmd, 100001);
		else if (ulpm == ULPM_BARE)
			reply(svc, cmd, NULL, 0);
	} else {
		if (tilt && cmd == XPRO_SNS_DEACTIVATE)
			tilt_open = false;
		result(svc, cmd, XPRO_RESULT_OK);
	}
	return 0;
}

static char status[256];

static void __attribute__((format(printf, 1, 2))) say(const char *fmt, ...)
{
	if (status[0])
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(status, sizeof status, fmt, ap);
	va_end(ap);
}

static bool in_state(const char *s)
{
	status[0] = 0;
	board->hub->status(say);
	return !strncmp(status + 5, s, strlen(s)) && status[5 + strlen(s)] == ',';
}

static void run(uint32_t ms)
{
	for (uint64_t end = now_us + (uint64_t)ms * 1000; now_us < end; now_us += 1000)
		board->hub->poll();
}

/* With the screen awake, as Settings starts Timepiece, tilt is off. */
static void start(void)
{
	CHECK(board->hub->init());
	run(1500);
	CHECK(in_state("ready"));
	CHECK(board->hub->tilt_set_enabled(false) && !tilt_open);
}

/* An answer other than OK gives the panel back and leaves the hub as it
 * was, tilt off again; no answer leaves the panel with the hub, which
 * may have it. Wrist tilt is open at the request unless tilt-to-wake is
 * off or the hub would not open it. */
static void timepiece(int mode, bool want, const char *state)
{
	unsigned requests = ulpm_requests, before = reclaims;
	ulpm = mode;
	logged[0] = 0;
	tilt_at_ulpm = false;
	tilt_option = 0;
	CHECK(board->hub->show_timepiece() == want);
	CHECK(ulpm_requests == requests + !deaf);
	CHECK(released == want && reclaims == before + !want);
	CHECK(in_state(state));
	CHECK(irq_on[MCU_WAKE] == !want && irq_on[GESTURE] == !want);
	bool raise = tilt_setting != TILT_OFF && !refuse_tilt && !deaf;
	CHECK(tilt_at_ulpm == (raise && ulpm_requests > requests));
	CHECK(!raise || tilt_option == 1);
	CHECK(tilt_open == (want && raise));
}

static uint8_t *flp_record(uint8_t *p, bool passed, float lat, float lon, float accuracy)
{
	memset(p, 0, XPRO_FLP_RECORD);
	p[0] = XPRO_FLP_FIX;
	p[1] = passed;
	memcpy(p + 4, &lat, 4);
	memcpy(p + 8, &lon, 4);
	memcpy(p + 16, &accuracy, 4);
	return p + XPRO_FLP_RECORD;
}

static void gps(void)
{
	struct hub_fix f[20];
	CHECK(!board->hub->take_fixes(f, 20));
	CHECK(board->hub->gps_set_enabled(true));
	CHECK(flp_batches == 1 && flp_period == 1000 && flp_activations == 1);
	board->hub->gps_set_enabled(true);
	CHECK(flp_activations == 1);

	uint8_t r[8 + 3 * XPRO_FLP_RECORD] = { 1, 1, XPRO_FLP, 2, 1, 0, 3, 3 * XPRO_FLP_RECORD };
	uint8_t *p = r + 8;
	p[0] = XPRO_FLP_SATELLITES;
	p[5] = 9;
	p = flp_record(p + XPRO_FLP_RECORD, false, 1, 2, 90);
	flp_record(p, true, 52.5f, 5.25f, 6);
	reply(XPRO_SVC_SENSOR, XPRO_SNS_REPORT, r, sizeof r);
	run(10);
	CHECK(board->hub->take_fixes(f, 20) == 1 && f[0].lat == 52.5f && f[0].lon == 5.25f &&
	      f[0].accuracy == 6);
	CHECK(!board->hub->take_fixes(f, 20));

	for (int i = 0; i < 18; i++) {
		uint8_t one[8 + XPRO_FLP_RECORD] = { 1, 1, XPRO_FLP, 2, 1, 0, 3, XPRO_FLP_RECORD };
		flp_record(one + 8, true, (float)i, 0, 5);
		reply(XPRO_SVC_SENSOR, XPRO_SNS_REPORT, one, sizeof one);
		run(10);
	}
	CHECK(board->hub->take_fixes(f, 3) == 3 && f[0].lat == 2 && f[2].lat == 4);
	CHECK(board->hub->take_fixes(f, 20) == 13 && f[12].lat == 17);

	CHECK(board->hub->gps_set_enabled(false));
	CHECK(flp_deactivations == 1);
	reply(XPRO_SVC_SENSOR, XPRO_SNS_REPORT, r, sizeof r);
	run(10);
	CHECK(!board->hub->take_fixes(f, 20));
}

static void pressure_report(uint32_t pa)
{
	const uint8_t r[] = { 1, 1, XPRO_PRESSURE, 2, 1, 0, 3, 4, pa, pa >> 8, pa >> 16, pa >> 24 };
	reply(XPRO_SVC_SENSOR, XPRO_SNS_REPORT, r, sizeof r);
}

static void pressure(void)
{
	int32_t p = 0;
	CHECK(!board->hub->pressure_start());
	start();
	CHECK(board->hub->pressure_start() && pressure_open && pressure_period == 1000);
	run(10);
	CHECK(!board->hub->take_pressure(&p));
	pressure_report(101325);
	run(10);
	CHECK(!pressure_open);
	pressure_report(100000);
	run(10);
	CHECK(board->hub->take_pressure(&p) && p == 4150272 && !board->hub->take_pressure(&p));

	unsigned opens = pressure_opens;
	CHECK(board->hub->pressure_start() && board->hub->pressure_start());
	CHECK(pressure_open && pressure_opens == opens + 1);
	pressure_report(0);
	run(4900);
	CHECK(pressure_open);
	run(200);
	CHECK(!pressure_open && !board->hub->take_pressure(&p));

	CHECK(board->hub->pressure_start() && pressure_open);
	const struct device_state awake = { .awake = true }, asleep = { 0 };
	board->hub->device_changed(asleep, awake);
	CHECK(!pressure_open);
	board->hub->device_changed(awake, asleep);
}

int main(void)
{
	CHECK(!board->hub->show_timepiece());
	CHECK(!released && !ulpm_requests && !reclaims);

	start();
	gps();
	timepiece(ULPM_REFUSED, false, "ready");
	CHECK(strstr(logged, "refused (100001)"));
	timepiece(ULPM_BARE, false, "ready");
	CHECK(strstr(logged, "without a result") && !strstr(logged, "refused"));
	deaf = true;
	timepiece(ULPM_OK, false, "ready");
	deaf = false;
	timepiece(ULPM_OK, true, "timepiece");

	start();
	released = false;
	timepiece(ULPM_SILENT, true, "timepiece");
	CHECK(strstr(logged, "no watch mode reply"));

	start();
	tilt_setting = TILT_OFF;
	released = false;
	timepiece(ULPM_OK, true, "timepiece");
	CHECK(!strstr(logged, "wrist tilt"));
	tilt_setting = TILT_FACE;

	start();
	refuse_tilt = true;
	released = false;
	timepiece(ULPM_OK, true, "timepiece");
	CHECK(strstr(logged, "wrist tilt not on"));
	refuse_tilt = false;

	pressure();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
