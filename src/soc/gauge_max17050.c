/* smelt's battery: a MAX17050 gauge on I2C and a wireless receiver that
 * charges the cell, which charge_policy tells to stop through its
 * termination line. The gauge keeps the cell model the vendor loaded
 * into it, and is left alone until its status says it lost power and the
 * model with it; the board's copy of the model is then written back the
 * way the vendor's driver does it, without which the percentage means
 * nothing and charging stays off. The PMIC's charger is not touched; of its registers only the USB path's
 * status is read, which is how the vendor sees USB too.
 *
 * A MAX17055 found instead is told by its name register and loads its
 * own kind of model, also when the vendor's version is missing from its
 * spare register.
 *
 * On the charger: the dock line is low while on the pad, and as for the
 * vendor, that counts as charging. USB through the pogo pins counts as a
 * cable too, but the pad does not bring up USB. The line glitches, so it
 * only counts once it has held its level for DOCK_DEBOUNCE_MS. */
#include "asteroid.h"
#include "board/board.h"
#include "present.h"
#include "soc/max17050.h"
#include "soc/charge_policy.h"
#include "soc/gauge_max17050.h"

#define BUS              (board->gauge.i2c.bus)
#define ADDR             (board->gauge.i2c.addr)
#define GPIO_DOCK        (board->gauge.dock)
#define MPM_PIN_DOCK     (board->gauge.dock_mpm)
#define GPIO_CHARGE_N    (board->gauge.charge_n)
#define GPIO_CHARGE_TERM (board->gauge.charge_term)
#define GPIO_CHARGE_RATE (board->gauge.charge_rate)
#define BUS_HZ           200000
#define POLL_MS          30000
#define DOCK_DEBOUNCE_MS 2000
#define DOCK_PULSE_MS    1500

static bool ready, wake_armed, dock_state, dock_settling, dock_plugged;
static volatile bool dock_irq;
static volatile uint32_t pulse_t;
static volatile bool pulsed;
static uint32_t soc = 50, poll_t, dock_t, usb_gone_t;
static bool usb_was;
#define USB_GONE_MS 1000
static uint16_t last_status;
static unsigned errors;
static bool is_17055;
/* Whether a MAX17055 takes its temperature from the host now, and
 * which QRTable00 and 10 it has. */
static bool tex_on;
static const uint16_t *qrtbl_now;
static struct charge_policy policy;

static int rd(uint8_t reg, uint16_t *v)
{
	uint8_t b[2];
	int ret = i2c_reg_read(BUS, ADDR, reg, b, 2);
	if (ret) {
		errors++;
		return ret;
	}
	*v = (uint16_t)(b[0] | b[1] << 8);
	return 0;
}

static int wr(uint8_t reg, uint16_t v)
{
	uint8_t b[3] = { reg, (uint8_t)v, (uint8_t)(v >> 8) };
	int ret = i2c_xfer(BUS, ADDR, b, 3, NULL, 0);
	if (ret)
		errors++;
	return ret;
}

/* Written until it reads back, as the vendor's driver does. */
static int wr_verify(uint8_t reg, uint16_t v)
{
	uint16_t back = ~v;
	for (int i = 0; i < 8; i++) {
		if (!wr(reg, v) && !rd(reg, &back) && back == v)
			return 0;
	}
	return -EIO;
}

/* The vendor driver's start after a power loss: its register overrides,
 * the configuration, the characterisation table under the model lock,
 * the cell's own parameters and capacities, then the state of charge
 * seeded from the voltage-only estimate and the lost-power flag cleared.
 * The model is checked word for word and must read as zeros once
 * locked; a step that does not take leaves the flag set, so the
 * percentage stays untrusted and the load is tried again later. */
static bool model_load(void)
{
	const struct max17050_model *m = board->gauge.model;
	uint16_t v, vfsoc, status;
	int ret = wr(MAX17050_TGAIN, m->tgain) | wr(MAX17050_TOFF, m->toff) | wr(0x01, 0xff00) |
		  wr(0x02, 0x7f80) | wr(MAX17050_CONFIG, m->config) |
		  wr(MAX17050_DESIGNCAP, m->design_cap) | wr(MAX17050_ICHGTERM, m->ichgt_term) |
		  wr(MAX17050_LEARNCFG, m->learn_cfg) | wr(MAX17050_FILTERCFG, m->filter_cfg) |
		  wr(MAX17050_RELAXCFG, m->relax_cfg) | wr(MAX17050_FULLCAP, m->fullcap) |
		  wr(MAX17050_FULLCAPNOM, m->fullcapnom);
	if (m->misc_cfg)
		ret |= wr(MAX17050_MISCCFG, m->misc_cfg);
	if (m->v_empty)
		ret |= wr(MAX17050_VEMPTY, m->v_empty);
	if (m->iavg_empty)
		ret |= wr(MAX17050_IAVG_EMPTY, m->iavg_empty);
	delay_ms_fed(500);
	ret |= wr(MAX17050_CONFIG, m->config) | wr(MAX17050_LEARNCFG, m->learn_cfg) |
	       wr(MAX17050_FILTERCFG, m->filter_cfg) | wr(MAX17050_RELAXCFG, m->relax_cfg) |
	       wr(MAX17050_FULLSOCTHR, m->full_soc_thresh);
	ret |= wr(MAX17050_MLOCK1, MAX17050_MLOCK1_UNLOCK) |
	       wr(MAX17050_MLOCK2, MAX17050_MLOCK2_UNLOCK);
	for (unsigned i = 0; i < MAX17050_MODEL_WORDS; i++)
		ret |= wr((uint8_t)(MAX17050_MODEL + i), m->cell[i]);
	for (unsigned i = 0; i < MAX17050_MODEL_WORDS; i++)
		if (rd((uint8_t)(MAX17050_MODEL + i), &v) || v != m->cell[i])
			ret = -EIO;
	ret |= wr(MAX17050_MLOCK1, 0) | wr(MAX17050_MLOCK2, 0);
	for (unsigned i = 0; i < MAX17050_MODEL_WORDS; i++)
		if (rd((uint8_t)(MAX17050_MODEL + i), &v) || v)
			ret = -EIO;
	if (ret) {
		log_printf("gauge: cell model not taken\n");
		return false;
	}
	ret = wr_verify(MAX17050_RCOMP0, m->rcomp0) | wr_verify(MAX17050_TEMPCO, m->tempco) |
	      wr_verify(MAX17050_ICHGTERM, m->ichgt_term) |
	      wr_verify(MAX17050_QRTBL00, m->qrtbl[0]) | wr_verify(MAX17050_QRTBL10, m->qrtbl[1]) |
	      wr_verify(MAX17050_QRTBL20, m->qrtbl[2]) | wr_verify(MAX17050_QRTBL30, m->qrtbl[3]);
	ret |= wr_verify(MAX17050_FULLCAP, m->fullcap) | wr(MAX17050_DESIGNCAP, m->design_cap) |
	       wr_verify(MAX17050_FULLCAPNOM, m->fullcapnom);
	delay_ms_fed(350);
	/* Without it the charge left would be made up; power on reset stays
	 * set for another try. */
	if (rd(MAX17050_VFSOC, &vfsoc)) {
		log_printf("gauge: no charge by voltage, cell model not loaded\n");
		return false;
	}
	ret |= wr(MAX17050_VFSOC0_ENABLE, MAX17050_VFSOC0_UNLOCK) |
	       wr_verify(MAX17050_VFSOC0, vfsoc) | wr(MAX17050_VFSOC0_ENABLE, 0);
	ret |= wr_verify(MAX17050_CYCLES, MAX17050_INIT_CYCLES);
	uint16_t remcap = max17050_calc_remcap(vfsoc, m->fullcapnom);
	ret |= wr_verify(MAX17050_REMCAP, remcap) | wr_verify(MAX17050_REPCAP, remcap) |
	       wr_verify(MAX17050_DQACC, max17050_calc_dqacc(m->fullcap)) |
	       wr_verify(MAX17050_DPACC, MAX17050_DPACC_200) |
	       wr_verify(MAX17050_FULLCAP, m->fullcap) | wr(MAX17050_DESIGNCAP, m->design_cap) |
	       wr_verify(MAX17050_FULLCAPNOM, m->fullcapnom) | wr(MAX17050_REPSOC, vfsoc);
	ret |= rd(MAX17050_STATUS, &status);
	if (!ret)
		ret = wr(MAX17050_STATUS, status & ~0x0002) | wr(MAX17050_CONFIG_VER, m->version);
	log_printf("gauge: cell model %s, %u%% by voltage\n", ret ? "not fully loaded" : "loaded",
		   vfsoc >> 8);
	return !ret;
}

static int wr_volatile(uint8_t reg, uint16_t v)
{
	uint16_t back = ~v;
	for (int i = 0; i < 8; i++) {
		wr(reg, v);
		delay_ms(5);
		if (!rd(reg, &back) && back == v)
			return 0;
	}
	return -EIO;
}

static bool wait_clear(uint8_t reg, uint16_t bits)
{
	uint16_t v = bits;
	for (int i = 0; i < 100; i++) {
		delay_ms_fed(10);
		if (!rd(reg, &v) && !(v & bits))
			return true;
	}
	return false;
}

static int update_bits(uint8_t reg, uint16_t mask, uint16_t v)
{
	uint16_t old;
	int ret = rd(reg, &old);
	return ret ? ret : wr(reg, (uint16_t)((old & ~mask) | v));
}

/* The MAX17055 vendor driver's full model load: the registers it
 * overrides out of hibernation, the table under the model lock once the
 * gauge is ready, the cell's numbers, then the gauge's own load command,
 * hibernation back on and the version stamped. */
static bool model_load_17055(void)
{
	const struct max17055_model *m = board->gauge.model_17055;
	static const uint8_t por_regs[] = {
		MAX17050_TGAIN,    MAX17050_TOFF,      MAX17055_CGAIN,      MAX17055_COFF,
		MAX17055_TCURVE,   MAX17055_IALRT_TH,  MAX17055_VALRT_TH,   MAX17055_TALRT_TH,
		MAX17055_SALRT_TH, MAX17050_CONFIG,    MAX17055_CONFIG2,    MAX17055_SHDN_TIMER,
		MAX17055_AT_RATE,  MAX17050_FILTERCFG, MAX17050_RELAXCFG,   MAX17050_MISCCFG,
		MAX17055_HIBCFG,   MAX17055_CONVGCFG,  MAX17050_FULLSOCTHR, MAX17050_IAVG_EMPTY,
	};
	const uint16_t por_vals[] = {
		m->tgain,    m->toff,       m->cgain,           m->coff,
		m->tcurve,   m->ialrt_th,   m->valrt_th,        m->talrt_th,
		m->salrt_th, m->config,     m->config2,         m->shdn_timer,
		m->at_rate,  m->filter_cfg, m->relax_cfg,       m->misc_cfg,
		m->hib_cfg,  m->convg_cfg,  m->full_soc_thresh, m->iavg_empty,
	};
	uint16_t v, vfsoc;
	int ret = 0;
	for (unsigned i = 0; i < sizeof por_regs; i++)
		if (por_vals[i])
			ret |= wr(por_regs[i], por_vals[i]);
	ret |= wr(MAX17055_COMMAND, MAX17055_SOFT_WAKEUP) |
	       update_bits(MAX17055_HIBCFG, MAX17055_HIBCFG_ENHIB, 0) | wr(MAX17055_COMMAND, 0);
	if (!wait_clear(MAX17055_FSTAT, MAX17055_FSTAT_DNR))
		log_printf("gauge: still not ready after its reset\n");
	ret |= wr(MAX17050_MLOCK1, MAX17050_MLOCK1_UNLOCK) |
	       wr(MAX17050_MLOCK2, MAX17050_MLOCK2_UNLOCK);
	for (unsigned i = 0; i < MAX17050_MODEL_WORDS; i++)
		ret |= wr((uint8_t)(MAX17050_MODEL + i), m->cell[i]);
	for (unsigned i = 0; i < MAX17050_MODEL_WORDS; i++)
		if (rd((uint8_t)(MAX17050_MODEL + i), &v) || v != m->cell[i])
			ret = -EIO;
	ret |= wr(MAX17050_MLOCK1, 0) | wr(MAX17050_MLOCK2, 0);
	for (unsigned i = 0; i < MAX17050_MODEL_WORDS; i++)
		if (rd((uint8_t)(MAX17050_MODEL + i), &v) || v)
			ret = -EIO;
	if (ret) {
		log_printf("gauge: cell model not taken\n");
		return false;
	}
	ret = wr_verify(MAX17050_DESIGNCAP, m->design_cap) |
	      wr_verify(MAX17050_DQACC, max17050_calc_dqacc(m->design_cap)) |
	      wr_verify(MAX17050_DPACC, MAX17050_DPACC_200) |
	      wr_verify(MAX17050_ICHGTERM, m->ichgt_term) | wr_verify(MAX17050_VEMPTY, m->v_empty) |
	      wr_verify(MAX17050_RCOMP0, m->rcomp0) | wr_verify(MAX17050_TEMPCO, m->tempco) |
	      wr_verify(MAX17050_QRTBL00, m->qrtbl[0]) | wr_verify(MAX17050_QRTBL10, m->qrtbl[1]);
	ret |= wr_volatile(MAX17050_REPCAP, 0);
	if (rd(MAX17050_VFSOC, &vfsoc)) {
		log_printf("gauge: no charge by voltage, cell model not loaded\n");
		return false;
	}
	ret |= wr(MAX17055_COMMAND, MAX17050_VFSOC0_UNLOCK) | wr_verify(MAX17050_VFSOC0, vfsoc) |
	       wr(MAX17055_COMMAND, 0);
	ret |= wr_verify(MAX17050_FULLCAP, m->design_cap) |
	       wr_verify(MAX17050_FULLCAPNOM, m->design_cap);
	if (m->learn_cfg)
		ret |= wr_verify(MAX17050_LEARNCFG, m->learn_cfg);
	ret |= update_bits(MAX17055_CONFIG2, MAX17055_CONFIG2_LDMDL, MAX17055_CONFIG2_LDMDL);
	if (!wait_clear(MAX17055_CONFIG2, MAX17055_CONFIG2_LDMDL))
		ret = -ETIMEDOUT;
	if (m->qrtbl[2])
		ret |= wr(MAX17050_QRTBL20, m->qrtbl[2]);
	if (m->qrtbl[3])
		ret |= wr(MAX17050_QRTBL30, m->qrtbl[3]);
	ret |= update_bits(MAX17055_HIBCFG, MAX17055_HIBCFG_ENHIB, MAX17055_HIBCFG_ENHIB);
	if (!ret)
		ret = wr(MAX17055_USERMEM1, MAX17055_VERSION) |
		      update_bits(MAX17050_STATUS, 0x0002, 0);
	log_printf("gauge: cell model %s, %u%% by voltage\n", ret ? "not fully loaded" : "loaded",
		   vfsoc >> 8);
	return !ret;
}

static bool has_model(void)
{
	return is_17055 ? board->gauge.model_17055 != NULL : board->gauge.model != NULL;
}

/* A reload resets the gauge's temperature source and QRTables too. */
static bool load(void)
{
	tex_on = false;
	qrtbl_now = NULL;
	return is_17055 ? model_load_17055() : model_load();
}

/* The gauge started over, as the vendor's driver does it: the model
 * locked and the flag cleared, then the reset command until the flag
 * is back. */
static bool soft_reset(void)
{
	uint16_t v, a = 1, b = 1;
	for (unsigned i = 0; i < 8 && (a || b); i++) {
		wr(MAX17050_MLOCK1, 0);
		wr(MAX17050_MLOCK2, 0);
		if (!rd(MAX17050_STATUS, &v))
			wr(MAX17050_STATUS, v & ~0x0002);
		if (rd(MAX17050_MLOCK1, &a) || rd(MAX17050_MLOCK2, &b))
			a = 1;
	}
	if (a || b)
		return false;
	for (unsigned i = 0; i < 8; i++) {
		wr(MAX17050_VFSOC0_ENABLE, 0x000f);
		delay_ms(3);
		if (!rd(MAX17050_STATUS, &v) && (v & 0x0002))
			return true;
	}
	return false;
}

/* USB taken out, for long enough to be meant. */
static void usb_check(uint32_t now)
{
	bool usb = vbus_is_present();
	if (usb)
		usb_gone_t = 0;
	else if (usb_was)
		usb_gone_t = now | 1;
	usb_was = usb;
	if (!usb_gone_t || now - usb_gone_t < USB_GONE_MS)
		return;
	usb_gone_t = 0;
	if (!ready || !board->gauge.model || is_17055)
		return;
	bool ok = soft_reset();
	log_printf("gauge: usb out, %s\n", ok ? "started over" : "would not start over");
	if (ok) {
		model_load();
		poll_t = now - POLL_MS;
	}
}

/* For the console: the model written again, whatever the status. */
bool gauge_model_load(void)
{
	return ready && has_model() && load();
}

/* Loads the model when the status says it is gone. */
static void model_check(void)
{
	uint16_t status, version = MAX17055_VERSION;
	if (!ready || !has_model() || rd(MAX17050_STATUS, &status) ||
	    (is_17055 && rd(MAX17055_USERMEM1, &version)))
		return;
	if (max17050_has_lost_model(status))
		log_printf("gauge: lost its cell model, loading it\n");
	else if (version != MAX17055_VERSION)
		log_printf("gauge: model version %04x, loading the cell model\n", version);
	else
		return;
	load();
}

/* On the pad the receiver holds its line low. An older one has a line
 * that is high while it charges and another that is high with it and
 * pulsed high while it sits on the pad without charging: there the
 * watch is off the pad once neither has been seen for a while. */
static bool dock_line(void)
{
	if (!board->gauge.dock_pulses)
		return !gpio_get(GPIO_DOCK);
	return gpio_get(board->gauge.charging) || gpio_get(GPIO_DOCK) ||
	       (pulsed && time_ms() - pulse_t < DOCK_PULSE_MS);
}

static bool docked(void)
{
	return dock_state;
}

static uint32_t percent(uint16_t repsoc)
{
	if (board->gauge.soc_full > board->gauge.soc_empty)
		return max17050_calc_scaled_percent(repsoc, board->gauge.soc_full,
						    board->gauge.soc_empty);
	return is_17055 ? max17055_calc_percent(repsoc) : max17050_calc_percent(repsoc);
}

static void refresh(void)
{
	uint16_t v;
	if (!ready)
		return;
	if (!rd(MAX17050_REPSOC, &v))
		soc = is_17055 ? percent(v) : max17050_calc_percent(v);
	if (!rd(MAX17050_STATUS, &v))
		last_status = v;
}

/* The lines stay as the bootloader left them until the first decision:
 * a stop, however short, can turn the pad off until the watch is lifted. */
static void charge_lines(bool stop, bool reduced)
{
	static bool driven;
	gpio_set(GPIO_CHARGE_TERM, stop);
	if (GPIO_CHARGE_RATE)
		gpio_set(GPIO_CHARGE_RATE, reduced);
	if (!driven) {
		driven = true;
		gpio_config(GPIO_CHARGE_TERM, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		if (GPIO_CHARGE_RATE)
			gpio_config(GPIO_CHARGE_RATE, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	}
}

/* Anything unknown about the cell or the gauge stops charging. */
static void charge_check(void)
{
	uint16_t t = 0, c = 0, level = 0, status = 0, v = 0;
	bool valid = ready && !rd(MAX17050_TEMP, &t) && !rd(MAX17050_REPSOC, &level) &&
		     !rd(MAX17050_STATUS, &status) && !rd(MAX17050_VCELL, &v) &&
		     !max17050_is_battery_missing(status) && !max17050_has_lost_model(status);
	int temp = max17050_calc_decidegrees(t);
	bool current_valid = ready && !rd(MAX17050_AVGCURRENT, &c);
	struct charge_input in = {
		.now = time_ms(),
		.valid = valid && charge_is_temp_plausible(temp),
		.current_valid = current_valid,
		.temp = temp,
		.percent = max17050_calc_percent(level),
		.voltage_mv = max17050_calc_mv(v),
		.charge_ma = current_valid ? -max17050_calc_ua(c, board->rsense_uohm) / 1000 : 0,
	};
	bool was = policy.stopped, rate = policy.reduced, stop = charge_policy_step(&policy, &in);
	charge_lines(stop, policy.reduced);
	if (stop != was || policy.reduced != rate)
		log_printf("gauge: charging %s%s at %s C, %lu mV, %lu%%%s\n",
			   stop ? "stopped" : "allowed", policy.reduced ? ", reduced" : "",
			   fmt_decidegrees(temp), in.voltage_mv, in.percent,
			   in.valid ? "" : ", gauge not trusted");
	if (in.valid && temp >= CHARGE_POWER_OFF_TEMP) {
		log_printf("gauge: %s C, powering off\n", fmt_decidegrees(temp));
		power_off_arm();
		reboot();
	}
}

static bool probe_at(uint32_t hz)
{
	uint16_t id = 0;
	int ret = i2c_init(BUS, board->gauge.i2c.sda, board->gauge.i2c.scl, board->gauge.i2c.func,
			   hz);
	if (!ret)
		ret = rd(MAX17050_DEVNAME, &id);
	if (ret || (id != MAX17050_DEVNAME_ID && !max17055_is_devname(id))) {
		log_printf("gauge: not found (%d, id %04x)\n", ret, id);
		return false;
	}
	ready = true;
	is_17055 = id != MAX17050_DEVNAME_ID;
	/* What the vendor sets at every start: RepSOC held at 99 % until
	 * full, and its alerts from RepSOC. */
	if (is_17055) {
		wr(MAX17055_SOCHOLD, MAX17055_SOCHOLD_ON);
		update_bits(MAX17050_MISCCFG, MAX17055_MISCCFG_SACFG, 0);
	}
	model_check();
	refresh();
	poll_t = time_ms();
	return true;
}

static bool probe(void)
{
	return probe_at(BUS_HZ);
}

static void gauge_init(void)
{
	gpio_config(GPIO_DOCK, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	if (board->gauge.dock_pulses)
		gpio_config(board->gauge.charging, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	/* The factory kill circuit disconnects the battery while USB powers
	 * the watch and keeps it so until it is disarmed, so the first unplug
	 * cuts the power. The bootloader leaves the pin low (armed); the
	 * vendor kernel drives it high unless a factory cable is in. */
	if (board->gauge.kill_disable) {
		gpio_config(board->gauge.kill_disable, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		gpio_set(board->gauge.kill_disable, 1);
	}
	dock_state = dock_line();
	if (!probe()) {
		charge_lines(true, true);
		return;
	}
	log_printf("gauge: max17050, %lu%%, status %04x%s, dock %u\n", soc, last_status,
		   max17050_has_lost_model(last_status) ? ", lost its cell model" : "", docked());
	charge_check();
}

/* A falling edge seen since the last look starts the wait again, as the
 * line may have come back between looks. */
static void dock_update(uint32_t now)
{
	bool edge = dock_irq;
	if (edge)
		dock_irq = false;
	bool line = dock_line();
	if (line == dock_state) {
		dock_settling = false;
		return;
	}
	/* A pulsed line's edges are what keeps it at its level. */
	if (!dock_settling || (edge && !board->gauge.dock_pulses)) {
		dock_settling = true;
		dock_t = now;
		return;
	}
	if (now - dock_t < DOCK_DEBOUNCE_MS)
		return;
	dock_settling = false;
	dock_state = line;
	dock_plugged = line;
	log_printf("gauge: dock %u, usb %u\n", line, vbus_is_present());
	present_clock_soon();
}

/* The MPM sees levels, so its wake-up on the dock line is armed only
 * while the line is high, or the watch would never stay asleep with it
 * low, on the dock or waiting out the debounce. */
static void gauge_poll(void)
{
	bool arm = !dock_line();
	uint32_t now = time_ms();
	if (arm != wake_armed) {
		wake_armed = arm;
		wake_pin_set(MPM_PIN_DOCK, arm ? WAKE_PIN_LOW : WAKE_PIN_OFF);
	}
	dock_update(now);
	if (board->gauge.usb_disturbs)
		usb_check(now);
	if (now - poll_t < POLL_MS)
		return;
	poll_t = now;
	model_check();
	refresh();
	charge_check();
}

static uint32_t gauge_percent(void)
{
	return soc;
}

static bool gauge_charging(void)
{
	return docked();
}

static bool gauge_cable(void)
{
	return docked() || vbus_is_present();
}

static bool gauge_usb(void)
{
	return vbus_is_present();
}

/* On the pad the charge limits need a look on time, asleep too, and so
 * does a dock line that changed. */
static uint32_t gauge_next_ms(void)
{
	uint32_t now = time_ms(), next = UINT32_MAX;
	if (dock_irq)
		return 1;
	if (board->gauge.dock_pulses && dock_state && !gpio_get(board->gauge.charging) &&
	    !gpio_get(GPIO_DOCK))
		next = ms_left(pulse_t, DOCK_PULSE_MS, now);
	if (dock_settling)
		next = ms_left(dock_t, DOCK_DEBOUNCE_MS, now);
	if (usb_gone_t) {
		uint32_t gone = ms_left(usb_gone_t, USB_GONE_MS, now);
		if (gone < next)
			next = gone;
	}
	if (docked()) {
		uint32_t poll = ms_left(poll_t, POLL_MS, now);
		if (poll < next)
			next = poll;
	}
	return next;
}

static void dock_edge(unsigned n)
{
	gpio_irq_ack(n);
	pulse_t = time_ms();
	pulsed = true;
	dock_irq = true;
}

static void charging_edge(unsigned n)
{
	gpio_irq_ack(n);
	dock_irq = true;
}

/* The dock line, and the PMIC's USB path for the pogo pins, which the
 * dock line does not see. */
static void gauge_cable_irq_init(void)
{
	gpio_irq_config(GPIO_DOCK, GPIO_IRQ_EDGE_FALLING, dock_edge);
	gpio_irq_enable(GPIO_DOCK);
	/* Put on the pad, the pulsed line only rises. */
	if (board->gauge.dock_pulses) {
		gpio_irq_config(board->gauge.charging, GPIO_IRQ_EDGE_RISING, charging_edge);
		gpio_irq_enable(board->gauge.charging);
	}
	vbus_irq_init();
}

/* The dock only once the line has settled low; USB on its own edge. */
static bool gauge_cable_irq(void)
{
	bool fired = dock_plugged;
	dock_plugged = false;
	return vbus_take_irq() || fired;
}

static uint32_t gauge_mv(void)
{
	uint16_t v;
	return ready && !rd(MAX17050_VCELL, &v) ? max17050_calc_mv(v) : 0;
}

static int32_t current(uint8_t reg)
{
	uint16_t v;
	return ready && !rd(reg, &v) ? max17050_calc_ua(v, board->rsense_uohm) : 0;
}

static int32_t gauge_ua(void)
{
	return current(MAX17050_CURRENT);
}

/* The gauge's own running average, not one since the last call. */
static int32_t gauge_avg_ua(void)
{
	return current(MAX17050_AVGCURRENT);
}

static const char *gauge_status(void)
{
	static char text[96];
	uint16_t t = 0;
	if (!ready)
		return "no gauge";
	int ret = rd(MAX17050_TEMP, &t), decidegrees = ret ? 0 : max17050_calc_decidegrees(t);
	snprintf(text, sizeof text,
		 "dock %u usb %u chg_n %u, %lu%%, %s C, status %04x%s, %u errors", docked(),
		 vbus_is_present(),
		 board->gauge.dock_pulses ? !gpio_get(board->gauge.charging) :
					    gpio_get(GPIO_CHARGE_N),
		 soc, fmt_decidegrees(decidegrees), last_status,
		 max17050_is_battery_missing(last_status) ? " no battery" : "", errors);
	return text;
}

const struct battery_driver battery_max17050 = {
	.init = gauge_init,
	.poll = gauge_poll,
	.get_next_ms = gauge_next_ms,
	.get_percent = gauge_percent,
	.is_charging = gauge_charging,
	.has_cable = gauge_cable,
	.is_on_usb = gauge_usb,
	.cable_irq_init = gauge_cable_irq_init,
	.take_cable_irq = gauge_cable_irq,
	.read_mv = gauge_mv,
	.read_ua = gauge_ua,
	.take_avg_ua = gauge_avg_ua,
	.set_asleep = max17050_charge_log,
	.read_status = gauge_status,
};

/* For a watch whose PMIC charges the cell and this gauge only measures it. */
bool max17050_probe(void)
{
	return probe();
}

void max17050_update(void)
{
	poll_t = time_ms();
	model_check();
	refresh();
}

/* A MAX17055 only reads the host's temperature with TEX set, and the
 * vendor switches it back to its own while asleep. */
static void tex(bool on)
{
	if (is_17055 && ready && on != tex_on &&
	    !update_bits(MAX17050_CONFIG, MAX17055_CONFIG_TEX, on ? MAX17055_CONFIG_TEX : 0))
		tex_on = on;
}

/* A MAX17055's cold QRTables, as its vendor swaps them by temperature. */
static void cold_qrtbl(int decidegrees)
{
	const struct max17055_model *m = board->gauge.model_17055;
	if (!is_17055 || !m)
		return;
	const uint16_t *q = max17055_cold_qrtbl(m, decidegrees);
	if (q == qrtbl_now)
		return;
	const uint16_t *w = q ? q : m->qrtbl;
	if (!wr(MAX17050_QRTBL00, w[0]) && !wr(MAX17050_QRTBL10, w[1]))
		qrtbl_now = q;
}

/* A gauge set to take the temperature from the host. */
void max17050_host_temp(int decidegrees)
{
	if (!ready)
		return;
	tex(true);
	wr(MAX17050_TEMP, (uint16_t)(int16_t)(decidegrees * 256 / 10));
	cold_qrtbl(decidegrees);
}

uint32_t max17050_get_soc(void)
{
	return soc;
}

uint32_t max17050_read_cell_mv(void)
{
	return gauge_mv();
}

int32_t max17050_read_cell_ua(void)
{
	return gauge_ua();
}

int32_t max17050_read_cell_avg_ua(void)
{
	return gauge_avg_ua();
}

uint16_t max17050_get_last_status(void)
{
	return last_status;
}

unsigned max17050_get_errors(void)
{
	return errors;
}

/* As the fuel gauge of a charger of its own. A gauge set to take the
 * temperature from the host reports the one it was last given, as the
 * vendor does, not its register run through the thermistor table above. */
#define READ_MIN_MS 1000
/* The charger's bus, at the speed the vendor runs it. */
#define FUEL_BUS_HZ 100000

static struct gauge_reading reading;
static bool have_reading;
static int host_decidegrees = 250;

/* A current read at a wake says little about the hours asleep; the
 * difference in the charge counter between two of these does. */
void max17050_charge_log(bool asleep)
{
	uint16_t qh, rep, full, repsoc, t = 0;
	if (!ready || rd(MAX17050_QH, &qh) || rd(MAX17050_REPCAP, &rep) ||
	    rd(MAX17050_FULLCAP, &full) || rd(MAX17050_REPSOC, &repsoc))
		return;
	int c = board->gauge.host_temp || rd(MAX17050_TEMP, &t) ? host_decidegrees :
								  max17050_calc_decidegrees(t);
	int32_t charge = max17050_calc_uah(qh, board->rsense_uohm) / 100;
	log_printf(
		"gauge: %s, counter %s%ld.%ld mAh, %ld of %ld mAh, %lu.%lu%%, %s C, status %04x\n",
		asleep ? "asleep" : "awake", charge < 0 ? "-" : "",
		(charge < 0 ? -charge : charge) / 10, (charge < 0 ? -charge : charge) % 10,
		max17050_calc_uah(rep, board->rsense_uohm) / 1000,
		max17050_calc_uah(full, board->rsense_uohm) / 1000,
		(uint32_t)repsoc * 10 / 256 / 10, (uint32_t)repsoc * 10 / 256 % 10,
		fmt_decidegrees(c), last_status);
}

static void take(void)
{
	uint16_t rep, v, c;
	model_check();
	refresh();
	if (rd(MAX17050_REPSOC, &rep) || rd(MAX17050_VCELL, &v) || rd(MAX17050_CURRENT, &c))
		return;
	uint16_t t = 0;
	int temp = board->gauge.host_temp || rd(MAX17050_TEMP, &t) ? host_decidegrees :
								     max17050_calc_decidegrees(t);
	reading = (struct gauge_reading){ max17050_calc_mv(v), percent(rep),
					  max17050_calc_ua(c, board->rsense_uohm), temp,
					  time_ms() };
	have_reading = true;
}

static bool fuel_init(void)
{
	if (!probe_at(FUEL_BUS_HZ))
		return false;
	take();
	log_printf("gauge: %s, %lu%%, status %04x%s\n", is_17055 ? "max17055" : "max17050",
		   reading.percent, last_status,
		   max17050_has_lost_model(last_status) ? ", lost its cell model" : "");
	return true;
}

static void fuel_poll(bool now)
{
	if (!ready) {
		probe_at(FUEL_BUS_HZ);
		return;
	}
	if (now || !have_reading || time_ms() - reading.read_t >= READ_MIN_MS)
		take();
}

static bool fuel_read(struct gauge_reading *g)
{
	if (!have_reading)
		return false;
	*g = reading;
	return true;
}

static void fuel_host_temp(int decidegrees)
{
	host_decidegrees = decidegrees;
	max17050_host_temp(decidegrees);
}

static void fuel_asleep(bool asleep)
{
	if (asleep)
		tex(false);
	max17050_charge_log(asleep);
}

static void fuel_power_off(void)
{
	tex(false);
}

/* Full shown as full: the reported capacity set to what is left and the
 * percentage to 100, as the vendor does when a full cell is unplugged. */
static void fuel_set_full(void)
{
	uint16_t rep;
	if (!ready || rd(MAX17050_REPCAP, &rep))
		return;
	wr_verify(MAX17050_FULLCAP, rep);
	wr_verify(MAX17050_REPSOC, 100 << 8);
	take();
}

const struct gauge_driver gauge_max17050 = {
	.init = fuel_init,
	.poll = fuel_poll,
	.read = fuel_read,
	.set_asleep = fuel_asleep,
	.power_off = fuel_power_off,
	.host_temp = fuel_host_temp,
	.set_full = fuel_set_full,
};
