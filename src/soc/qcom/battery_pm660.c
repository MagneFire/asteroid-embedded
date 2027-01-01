/* The PM660's charger (SMB2 at 0x1000-0x1600) and fuel gauge (FG Gen3 at
 * 0x4000-0x4400), on SPMI slave 0. The bootloader leaves the gauge's
 * SRAM to us: the cell's profile and thresholds are loaded at start as
 * qpnp-fg-gen3 loads them, when the gauge holds another. The charger is
 * set the way OPPO's driver sets it, to the limits of the cell's policy
 * for the battery temperature, with its hardware JEITA limits left as
 * they are. The charger learns from the gauge that the battery fell
 * below the zone's recharge voltage, which ends a charge inhibited at
 * plug-in; a finished charge also restarts there by toggling the charge
 * enable, as smb-lib does after a JEITA change. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "soc/charge_policy.h"
#include "soc/qcom/pm660_charge.h"

#define FG_MONOTONIC_SOC 0x4009
#define FG_SOC_INT_RT    0x4010
#define FG_SOC_RESTART   0x4048
#define FG_MEM_INT_RT    0x4410
#define FG_MEM_INTF_CFG  0x4450
#define FG_IMA_CTL       0x4451
#define FG_IMA_CFG       0x4452
#define FG_IMA_OPR_STS   0x4454
#define FG_IMA_EXP_STS   0x4455
#define FG_IMA_HW_STS    0x4456
#define FG_BEAT_COUNT    0x4457
#define FG_IMA_BYTE_EN   0x4460
#define FG_IMA_ADDR      0x4461
#define FG_IMA_ADDR_MSB  0x4462
#define FG_IMA_WR_DATA0  0x4463
#define FG_IMA_WR_DATA3  0x4466
#define FG_IMA_RD_DATA   0x4467
#define FG_IMA_RD_DATA3  0x446a
#define FG_DMA_STS       0x4470
#define FG_DMA_CTL       0x4471
#define FG_BATT_TEMP     0x4150
#define FG_THERM_C1      0x415c
#define FG_ESR_PULL_DN   0x4169
#define FG_IBATT_SENSING 0x4173
#define FG_VBATT         0x41a0
#define FG_IBATT         0x41a2
#define CHGR_STATUS_1    0x1006
#define CHGR_STATUS_2    0x1007
#define CHGR_ENABLE_CMD  0x1042
#define CHGR_CFG2        0x1051
#define CHGR_FCC         0x1061
#define CHGR_FV          0x1070
#define USBIN_APSD       0x1308
#define CMD_APSD         0x1341
#define USBIN_LOAD_CFG   0x1365
#define USBIN_ICL_OPTS   0x1366
#define USBIN_ICL        0x1370
#define USBIN_AICL_OPTS  0x1380
#define MISC_ICL_STATUS  0x1607
#define MISC_WD_CFG2     0x1653
#define CHARGE_ENABLE    BIT(0)
#define CHG_EN_BY_PIN    (BIT(7) | BIT(6))
#define BITE_STOPS_CHG   BIT(7)
#define ICL_OVERRIDE     BIT(4)
#define ICL_OVERRIDE_CMD BIT(1)
#define USBIN_HC_MODE    BIT(0)
#define AICL_OPTS_MASK   0xf8
#define AICL_HDC_EN      BIT(6)
#define AICL_RERUN_EN    BIT(4)
#define MEM_ACCESS_REQ   BIT(7)
#define IACS_SLCT        BIT(5)
#define IMA_CTL_MASK     (BIT(7) | BIT(6))
#define IMA_WR_EN        BIT(6)
#define IACS_RDY         BIT(1)
#define IMA_EXP_ERRORS   0xbb
#define BEAT_MASK        0x0f
#define IACS_CLR         BIT(2)
#define STATIC_CLK_EN    BIT(4)
#define DMA_ERRORS       (BIT(2) | BIT(1))
#define DMA_CLEAR_LOG    BIT(0)
#define MEM_XCP          BIT(1)
#define SOC_READY        BIT(1)
#define MSOC_EMPTY       BIT(5)
#define RESTART_GO       BIT(0)
#define ESR_PULL_DN_IVAL (BIT(3) | BIT(2))
#define IBATT_SOURCE     (BIT(1) | BIT(0))
#define IBATT_EXT_RSENSE BIT(0)

#define SRAM_ESR_PULSE 2
#define SRAM_CUTOFF_I  4
#define SRAM_CUTOFF    5
#define SRAM_SYS_TERM  6
#define SRAM_VBATT_FUL 7
#define SRAM_SYNC_SLP  14
#define SRAM_EMPTY_V   15
#define SRAM_FLOAT_V   16
#define SRAM_ESR_DISCH 17
#define SRAM_ESR_CHG   18
#define SRAM_PROFILE   24
#define SRAM_RSLOW_DIS 34
#define SRAM_RSLOW_CHG 51
#define SRAM_NOM_CAP   58
#define SRAM_INTEGRITY 79
#define SRAM_BATT_SOC  91
#define SRAM_CC_SOC    95
#define SRAM_CC_SOC_SW 96
#define SRAM_TRIES     3
#define IACS_TRIES     100
#define CLEAR_TRIES    250
#define NOM_CAP_MIN    50
#define NOM_CAP_MAX    10000

#define PROFILE_COMP_LEN   148
#define INTEGRITY_BYTE     3
#define PROFILE_LOAD_BIT   BIT(0)
#define BOOTLOADER_LOAD    BIT(1)
#define BOOTLOADER_RESTART BIT(2)
#define HLOS_RESTART       BIT(3)
#define RCONN_CONFIG       BIT(0)
/* qpnp-fg-gen3's default, and both trees' ESR timers (cycles). */
#define CHG_TERM_BASE_MA 75
#define ESR_CHG_INIT     0x00
#define ESR_CHG_MAX      0x60
#define ESR_AWAKE_INIT   0x40
#define ESR_AWAKE_MAX    0x60
#define ESR_ASLEEP       512
#define ESR_PULSE_MA     40

#define SOC_TRIES       5
#define CABLE_POLL_MS   10000
#define POLL_MS         60000
#define EMPTY_READINGS  2
#define EMPTY_MV_MAX    3500
#define RESTART_MS      2000
#define RESTART_POLL_MS 10
#define FALSE_EMPTY_MV  3700
#define RECOVER_MS      (10 * 60 * 1000)

static const struct pm660_cell *cell;
static struct gauge_reading reading;
static struct pm660_limits limits;
static bool ready, polled, have, cable, cable_told, set, asleep;
static uint32_t poll_t, errors, sram_errors;
static int32_t avg_cc, gauge_cc;
static uint32_t avg_t, gauge_t;
static bool avg_have, gauge_have;
static const char *gauge_since = "boot";
static unsigned empty_readings, ima_clears;
static bool empty_doubted, recovered;
static uint32_t recover_t;
static uint16_t recharge_set_mv;
static const char *profile_state = "none";
static uint16_t nom_mah;
static uint8_t status1, status2;

/* A masked write that has to read back, outside the 0xa0-0xff range
 * that needs SEC_ACCESS. */
static bool put(uint32_t reg, uint8_t mask, uint8_t v)
{
	uint8_t old;
	if (spmi_read(reg, &old, 1))
		return false;
	if ((old & mask) != v) {
		uint8_t n = (uint8_t)((old & ~mask) | v);
		if (spmi_write(reg, &n, 1) || spmi_read(reg, &old, 1))
			return false;
	}
	return (old & mask) == v;
}

/* fg-memif's fg_run_iacs_clear_sequence, with the wait for IMA_HW_STS
 * bounded as well. */
static bool ima_clear(void)
{
	uint8_t zero = 0, d, hw = 0, exp = 0;
	ima_clears++;
	if (!put(FG_IMA_CFG, IACS_CLR | STATIC_CLK_EN, IACS_CLR | STATIC_CLK_EN) ||
	    !put(FG_IMA_CTL, IMA_CTL_MASK, 0) ||
	    !put(FG_MEM_INTF_CFG, MEM_ACCESS_REQ | IACS_SLCT, MEM_ACCESS_REQ | IACS_SLCT))
		return false;
	delay_us(35);
	unsigned tries = CLEAR_TRIES;
	while (tries--) {
		if (spmi_write(FG_IMA_ADDR_MSB, &zero, 1) ||
		    spmi_write(FG_IMA_WR_DATA3, &zero, 1) || spmi_read(FG_IMA_RD_DATA3, &d, 1))
			return false;
		delay_us(35);
		if (spmi_read(FG_IMA_HW_STS, &hw, 1))
			return false;
		if (hw)
			continue;
		if (spmi_read(FG_IMA_EXP_STS, &exp, 1))
			return false;
		if (!exp)
			break;
	}
	bool ok = put(FG_IMA_CFG, IACS_CLR, 0);
	delay_us(5);
	ok = put(FG_MEM_INTF_CFG, MEM_ACCESS_REQ | IACS_SLCT, 0) && ok;
	delay_us(35);
	if (hw || exp)
		log_printf("battery: IMA error stays, hw %02x exp %02x\n", hw, exp);
	return ok && !hw && !exp;
}

/* fg_clear_ima_errors_if_any: true when an error was found, cleared or not. */
static bool ima_errors(bool check_hw)
{
	uint8_t exp, hw;
	if (spmi_read(FG_IMA_EXP_STS, &exp, 1) || spmi_read(FG_IMA_HW_STS, &hw, 1))
		return false;
	if (!(exp & IMA_EXP_ERRORS) && (!check_hw || (hw & 0x0f) == hw >> 4))
		return false;
	log_printf("battery: IMA error, exp %02x hw %02x, clearing\n", exp, hw);
	ima_clear();
	return true;
}

/* As fg_mem_xcp_irq_handler, and fg_memif_init before the first access. */
static void mem_xcp_clear(void)
{
	uint8_t dma;
	if (!spmi_read(FG_DMA_STS, &dma, 1))
		put(FG_DMA_CTL, DMA_CLEAR_LOG, dma & DMA_ERRORS ? DMA_CLEAR_LOG : 0);
	ima_errors(true);
}

static bool iacs_ready(void)
{
	delay_us(35);
	for (unsigned i = 0; i < IACS_TRIES; i++) {
		uint8_t sts;
		if (spmi_read(FG_IMA_OPR_STS, &sts, 1))
			return false;
		if (sts & IACS_RDY)
			return true;
		delay_us(50);
	}
	ima_errors(false);
	return false;
}

/* One 4-byte word of the gauge's SRAM through IMA in single mode, as
 * qpnp-fg-gen3 reads the PM660's, retried when the gauge's beat count
 * moved during it. */
static bool sram_try(uint8_t word, uint32_t *v)
{
	uint8_t cfg, b0, b1, d[4], addr[2] = { word, 0 };
	if (spmi_read(FG_MEM_INTF_CFG, &cfg, 1) || (cfg & MEM_ACCESS_REQ))
		return false;
	bool ok = put(FG_MEM_INTF_CFG, MEM_ACCESS_REQ | IACS_SLCT, MEM_ACCESS_REQ | IACS_SLCT) &&
		  put(FG_IMA_CTL, IMA_CTL_MASK, 0) && iacs_ready() &&
		  !spmi_write(FG_IMA_ADDR, addr, 2) && iacs_ready() &&
		  !spmi_read(FG_BEAT_COUNT, &b0, 1) && !spmi_read(FG_IMA_RD_DATA, d, 4) &&
		  !ima_errors(false) && iacs_ready() && !spmi_read(FG_BEAT_COUNT, &b1, 1) &&
		  (b0 & BEAT_MASK) == (b1 & BEAT_MASK);
	if (!put(FG_MEM_INTF_CFG, MEM_ACCESS_REQ | IACS_SLCT, 0))
		ok = false;
	if (ok)
		*v = (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 |
		     (uint32_t)d[3] << 24;
	return ok;
}

static bool sram_read(uint8_t word, uint32_t *v)
{
	for (unsigned i = 0; i < SRAM_TRIES; i++)
		if (sram_try(word, v))
			return true;
	sram_errors++;
	return false;
}

/* fg-memif's IMA write in single mode, a word at a time: BYTE_EN for the
 * bytes written, WR_DATA3 last since writing it starts the transaction. */
static bool sram_write_try(uint8_t word, uint8_t off, const uint8_t *buf, unsigned len)
{
	uint8_t cfg, zero = 0, addr[2] = { word, 0 };
	if (spmi_read(FG_MEM_INTF_CFG, &cfg, 1) || (cfg & MEM_ACCESS_REQ))
		return false;
	bool ok = put(FG_MEM_INTF_CFG, MEM_ACCESS_REQ | IACS_SLCT, MEM_ACCESS_REQ | IACS_SLCT) &&
		  put(FG_IMA_CTL, IMA_CTL_MASK, IMA_WR_EN) && iacs_ready() &&
		  !spmi_write(FG_IMA_ADDR, addr, 2);
	while (ok && len) {
		unsigned n = off + len > 4 ? 4u - off : len;
		uint8_t en = (uint8_t)(((1u << n) - 1) << off);
		ok = !spmi_write(FG_IMA_BYTE_EN, &en, 1) &&
		     !spmi_write(FG_IMA_WR_DATA0 + off, buf, n) &&
		     ((en & BIT(3)) || !spmi_write(FG_IMA_WR_DATA3, &zero, 1)) &&
		     !ima_errors(false);
		buf += n;
		len -= n;
		off = 0;
		if (ok && len) {
			addr[0]++;
			ok = !spmi_write(FG_IMA_ADDR, addr, 2);
		}
		ok = ok && iacs_ready();
	}
	if (!put(FG_MEM_INTF_CFG, MEM_ACCESS_REQ | IACS_SLCT, 0))
		ok = false;
	return ok;
}

static bool sram_write(uint8_t word, uint8_t off, const uint8_t *buf, unsigned len)
{
	for (unsigned i = 0; i < SRAM_TRIES; i++)
		if (sram_write_try(word, off, buf, len))
			return true;
	sram_errors++;
	return false;
}

static bool sram_bytes(uint8_t word, uint8_t *buf, unsigned len)
{
	for (unsigned i = 0; i < len; i += 4) {
		uint32_t v;
		if (!sram_read((uint8_t)(word + i / 4), &v))
			return false;
		for (unsigned j = 0; j < 4 && i + j < len; j++)
			buf[i + j] = (uint8_t)(v >> (8 * j));
	}
	return true;
}

static bool read_cc(int32_t *cc)
{
	uint32_t v;
	if (!ready || !sram_read(SRAM_CC_SOC, &v))
		return false;
	*cc = (int32_t)v;
	return true;
}

static uint16_t cc_mah(void)
{
	return nom_mah ? nom_mah : cell->mah;
}

static void read_nom_cap(void)
{
	uint32_t v;
	nom_mah = 0;
	if (sram_read(SRAM_NOM_CAP, &v) && (v & 0xffff) >= NOM_CAP_MIN &&
	    (v & 0xffff) <= NOM_CAP_MAX)
		nom_mah = (uint16_t)v;
}

static void gauge_mark(const char *why)
{
	gauge_have = read_cc(&gauge_cc);
	gauge_t = time_ms();
	gauge_since = why;
}

static void charge_off(void)
{
	set = false;
	bool ok = put(CHGR_CFG2, CHG_EN_BY_PIN, 0);
	if (!put(CHGR_ENABLE_CMD, CHARGE_ENABLE, 0) || !ok)
		errors++;
}

static bool apply(const struct pm660_limits *l)
{
	if (!l->charge) {
		charge_off();
		return true;
	}
	if (!put(CHGR_CFG2, CHG_EN_BY_PIN, 0) ||
	    !put(CHGR_FCC, 0xff, pm660_calc_fcc_code(l->charge_ma)) ||
	    !put(CHGR_FV, 0xff, pm660_calc_fv_code(l->float_mv))) {
		charge_off();
		errors++;
		return false;
	}
	set = put(CHGR_ENABLE_CMD, CHARGE_ENABLE, CHARGE_ENABLE);
	if (!set)
		errors++;
	return set;
}

/* Left to itself the charger takes 100 mA from a computer's port until
 * told the port was enumerated. OPPO's smb-lib sets the limit in
 * high-current mode instead, kept over APSD's, at least 500 mA.
 * USBIN_LOAD_CFG's override is the one for after APSD; with APSD done
 * before we get here, the ICL status stays at 100 mA without the
 * override command as well. */
static void set_input(void)
{
	uint8_t apsd, cmd;
	if (spmi_read(USBIN_APSD, &apsd, 1) ||
	    !put(USBIN_ICL, 0xff, pm660_calc_icl_code(pm660_calc_usb_icl_ma(cell, apsd))) ||
	    !put(USBIN_LOAD_CFG, ICL_OVERRIDE, ICL_OVERRIDE) ||
	    !put(USBIN_ICL_OPTS, USBIN_HC_MODE, USBIN_HC_MODE) || spmi_read(CMD_APSD, &cmd, 1)) {
		errors++;
		return;
	}
	if (cmd & ICL_OVERRIDE_CMD)
		return;
	/* Without APSD_RERUN, which would start detection again. */
	cmd = ICL_OVERRIDE_CMD;
	if (spmi_write(CMD_APSD, &cmd, 1))
		errors++;
}

/* The monotonic SoC has a copy beside it; a reading counts once both agree. */
static bool read_soc(uint8_t *raw)
{
	for (unsigned i = 0; i < SOC_TRIES; i++) {
		uint8_t b[2];
		if (spmi_read(FG_MONOTONIC_SOC, b, 2))
			return false;
		if (b[0] == b[1]) {
			*raw = b[0];
			return true;
		}
	}
	return false;
}

static bool read_gauge(struct gauge_reading *g)
{
	uint8_t soc, t[2], v[2], i[2];
	if (!read_soc(&soc) || spmi_read(FG_BATT_TEMP, t, 2) || spmi_read(FG_VBATT, v, 2) ||
	    spmi_read(FG_IBATT, i, 2))
		return false;
	g->percent = pm660_calc_fg_percent(soc);
	g->decidegrees = pm660_calc_fg_decidegrees(t[0], t[1]);
	g->voltage_mv = pm660_calc_fg_mv(v[0], v[1]);
	g->current_ua = pm660_calc_fg_ua(i[0], i[1]);
	g->read_t = time_ms();
	return true;
}

static uint32_t wait_ms(void)
{
	if (cable || !asleep || !have || empty_readings || empty_doubted)
		return cable ? CABLE_POLL_MS : POLL_MS;
	return charge_calc_empty_wait_ms(reading.percent, reading.current_ua, cell->mah);
}

/* fg_set_recharge_voltage, with the policy's voltage for the zone. */
static void set_recharge_mv(uint16_t mv)
{
	if (!mv || mv == recharge_set_mv)
		return;
	uint8_t code = pm660_calc_fg_thr_code(mv), old[4];
	if ((sram_bytes(SRAM_FLOAT_V, old, 4) && old[1] == code) ||
	    sram_write(SRAM_FLOAT_V, 1, &code, 1))
		recharge_set_mv = mv;
}

static void check_temp(bool valid)
{
	int t = reading.decidegrees;
	if (valid && t >= CHARGE_POWER_OFF_TEMP) {
		log_printf("battery: %s C, powering off\n", fmt_decidegrees(t));
		charge_off();
		power_off_arm();
		reboot();
	}
	struct pm660_limits l = { 0 };
	if (valid)
		pm660_limits(cell, t, &l);
	bool news = l.charge != limits.charge || l.charge_ma != limits.charge_ma ||
		    l.float_mv != limits.float_mv;
	if (news && !valid)
		log_printf("battery: no temperature, charging held off\n");
	else if (news)
		log_printf("battery: %s C, charging %s, %u mA to %u mV\n", fmt_decidegrees(t),
			   l.charge ? "allowed" : "held off", l.charge_ma, l.float_mv);
	limits = l;
	set_recharge_mv(l.recharge_mv);
}

static void recharge(void)
{
	if (!set || !pm660_chg_is_done(status1) || reading.voltage_mv >= limits.recharge_mv)
		return;
	log_printf("battery: %lu mV, charging again\n", reading.voltage_mv);
	if (!put(CHGR_ENABLE_CMD, CHARGE_ENABLE, 0) ||
	    !put(CHGR_ENABLE_CMD, CHARGE_ENABLE, CHARGE_ENABLE))
		errors++;
}

/* __fg_restart: the gauge estimates the SoC afresh, which also drops a
 * latched MSOC_EMPTY. SOC_READY is an edge interrupt there; here it is
 * seen dropping and coming back, or the wait times out as the kernel's. */
static bool fg_restart(uint32_t *ms)
{
	bool low = false, done = false;
	uint32_t t = 0;
	*ms = 0;
	if (!put(FG_SOC_RESTART, RESTART_GO, RESTART_GO))
		return false;
	for (; t < RESTART_MS && !done; t += RESTART_POLL_MS) {
		delay_ms(RESTART_POLL_MS);
		bool rdy = pmic_read(FG_SOC_INT_RT) & SOC_READY;
		low |= !rdy;
		done = low && rdy;
	}
	*ms = t;
	return put(FG_SOC_RESTART, RESTART_GO, 0) && done;
}

static void recover_empty(void)
{
	uint32_t now = time_ms(), ms;
	struct gauge_reading g;
	if (reading.voltage_mv <= FALSE_EMPTY_MV || !(pmic_read(FG_SOC_INT_RT) & MSOC_EMPTY) ||
	    (recovered && now - recover_t < RECOVER_MS))
		return;
	recovered = true;
	recover_t = now;
	bool ok = fg_restart(&ms);
	if (read_gauge(&g))
		reading = g;
	gauge_mark("restart");
	avg_have = false;
	log_printf("battery: MSOC_EMPTY at %lu mV, gauge restart %s after %lu ms, now %lu%%\n",
		   reading.voltage_mv, ok ? "done" : "timed out", ms, reading.percent);
	if (reading.percent)
		empty_doubted = false;
}

/* Nothing else powers the watch off before the cell runs flat. */
static void check_empty(void)
{
	if (cable || reading.percent) {
		empty_readings = 0;
		empty_doubted = false;
		return;
	}
	if (reading.voltage_mv > EMPTY_MV_MAX) {
		empty_readings = 0;
		if (!empty_doubted)
			log_printf("battery: gauge reads 0%% at %lu mV, not powering off\n",
				   reading.voltage_mv);
		empty_doubted = true;
		recover_empty();
		return;
	}
	if (++empty_readings < EMPTY_READINGS)
		return;
	log_printf("battery: empty (%lu mV), powering off\n", reading.voltage_mv);
	power_off_arm();
	reboot();
}

static void pm660_poll(void)
{
	if (!ready)
		return;
	uint32_t now = time_ms();
	bool cable_in = vbus_is_present();
	bool changed = cable_in != cable;
	cable = cable_in;
	if (changed && polled)
		gauge_mark(cable_in ? "plug" : "unplug");
	if (polled && !changed && now - poll_t < wait_ms())
		return;
	polled = true;
	poll_t = now;
	struct gauge_reading g;
	bool fresh = read_gauge(&g);
	if (fresh) {
		reading = g;
		have = true;
	} else {
		errors++;
	}
	status1 = pmic_read(CHGR_STATUS_1);
	status2 = pmic_read(CHGR_STATUS_2);
	if (pmic_read(FG_MEM_INT_RT) & MEM_XCP)
		mem_xcp_clear();
	check_temp(fresh && charge_is_temp_plausible(g.decidegrees));
	if (cable)
		set_input();
	apply(&limits);
	if (fresh) {
		recharge();
		check_empty();
	}
}

/* One of fg_hw_init's or fg_bp_params_config's values, a few bytes of
 * one SRAM word, scaled as qpnp-fg-gen3 encodes it. */
struct fg_param {
	uint8_t word, off, len;
	int64_t value, num, den;
};

static bool set_params(const struct pm660_cell *c, unsigned *n)
{
	const struct fg_param p[] = {
		{ SRAM_CUTOFF, 0, 2, c->cutoff_mv, 1000000, 244141 },
		{ SRAM_EMPTY_V, 3, 1, c->empty_mv - 2000, 1000, 15625 },
		{ SRAM_EMPTY_V, 1, 1, c->chg_term_ma, 100000, 390625 },
		{ SRAM_SYS_TERM, 0, 3, c->sys_term_ma, 1000000, 122070 },
		{ SRAM_CUTOFF_I, 0, 3, c->cutoff_ma, 1000000, 122070 },
		{ SRAM_EMPTY_V, 0, 1, CHG_TERM_BASE_MA, 1024, 1000 },
		{ SRAM_ESR_CHG, 0, 2, ESR_CHG_MAX, 1, 1 },
		{ SRAM_ESR_CHG, 2, 2, ESR_CHG_INIT, 1, 1 },
		{ SRAM_ESR_DISCH, 0, 2, ESR_AWAKE_MAX, 1, 1 },
		{ SRAM_ESR_DISCH, 2, 2, ESR_AWAKE_INIT, 1, 1 },
		{ SRAM_SYNC_SLP, 2, 1, c->sync_sleep_ma, 100000, 390625 },
		{ SRAM_ESR_PULSE, 3, 1, ESR_PULSE_MA, 100000, 390625 },
		{ SRAM_FLOAT_V, 2, 1, c->float_mv - 2000, 1000, 15625 },
		{ SRAM_VBATT_FUL, 0, 2, (int64_t)c->cc_cv_mv * 1000, 1000, 244141 },
	};
	bool ok = true;
	*n = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(p); i++) {
		int64_t e = p[i].value * p[i].num / p[i].den;
		uint8_t b[3], old[4];
		for (unsigned j = 0; j < p[i].len; j++)
			b[j] = (uint8_t)(e >> (8 * j));
		if (sram_bytes(p[i].word, old, 4) && !memcmp(old + p[i].off, b, p[i].len))
			continue;
		ok = sram_write(p[i].word, p[i].off, b, p[i].len) && ok;
		(*n)++;
	}
	return ok;
}

/* is_profile_load_required, with fg_update_batt_profile's copy of the
 * gauge's own Rconn into the profile first: 1 to load it, 0 when the
 * gauge holds it, -1 when the gauge cannot be read. */
static int profile_wanted(const uint8_t *profile, uint8_t *want)
{
	uint8_t integrity[4], held[PROFILE_COMP_LEN];
	memcpy(want, profile, PM660_PROFILE_LEN);
	if (!sram_bytes(SRAM_INTEGRITY, integrity, 4))
		return -1;
	if (integrity[0] & RCONN_CONFIG) {
		uint8_t r[4];
		if (sram_bytes(SRAM_RSLOW_CHG, r, 4))
			want[(SRAM_RSLOW_CHG - SRAM_PROFILE) * 4] = r[0];
		if (sram_bytes(SRAM_RSLOW_DIS, r, 4))
			want[(SRAM_RSLOW_DIS - SRAM_PROFILE) * 4] = r[0];
	}
	uint8_t v = integrity[INTEGRITY_BYTE];
	if (!(v & PROFILE_LOAD_BIT))
		return 1;
	v &= (uint8_t)~PROFILE_LOAD_BIT;
	if (v != HLOS_RESTART && v != BOOTLOADER_LOAD &&
	    v != (BOOTLOADER_LOAD | BOOTLOADER_RESTART))
		return 1;
	if (!sram_bytes(SRAM_PROFILE, held, PROFILE_COMP_LEN))
		return -1;
	return memcmp(held, want, PROFILE_COMP_LEN) != 0;
}

/* profile_load_work, for a cell with a profile. Its clear of the cycle
 * counter is left out: the profile's zeros cover that word. */
static void load_profile(void)
{
	static uint8_t want[PM660_PROFILE_LEN];
	const uint8_t integrity = HLOS_RESTART | PROFILE_LOAD_BIT;
	unsigned n;
	uint32_t ms;
	if (!cell->profile)
		return;
	if (!set_params(cell, &n))
		log_printf("battery: gauge thresholds not all set\n");
	int wanted = profile_wanted(cell->profile, want);
	if (wanted < 0) {
		profile_state = "unread";
		log_printf("battery: gauge profile unread, not loading it\n");
		return;
	}
	if (!wanted) {
		profile_state = "already loaded";
		log_printf("battery: gauge profile already loaded, %u thresholds set\n", n);
		return;
	}
	profile_state = "load failed";
	if (!put(FG_SOC_RESTART, RESTART_GO, 0) ||
	    !sram_write(SRAM_PROFILE, 0, want, PM660_PROFILE_LEN) ||
	    !sram_write(SRAM_INTEGRITY, INTEGRITY_BYTE, &integrity, 1)) {
		log_printf("battery: gauge profile not written\n");
		return;
	}
	bool ok = fg_restart(&ms);
	profile_state = "loaded";
	log_printf("battery: gauge profile loaded, restart %s after %lu ms, %u thresholds set\n",
		   ok ? "done" : "timed out", ms, n);
}

static void pm660_init(void)
{
	cell = board->gauge.pm660_cell;
	if (!pmic_is_pm660() || !cell) {
		log_printf("battery: no PM660 cell\n");
		return;
	}
	/* As qpnp-fg-gen3 and qpnp-smb2 set them at probe. */
	if (spmi_write(FG_THERM_C1, cell->therm_coeffs, sizeof cell->therm_coeffs) ||
	    !put(FG_IBATT_SENSING, IBATT_SOURCE, IBATT_EXT_RSENSE) ||
	    !put(MISC_WD_CFG2, BITE_STOPS_CHG, 0) || !put(FG_ESR_PULL_DN, ESR_PULL_DN_IVAL, 0) ||
	    !put(USBIN_AICL_OPTS, AICL_OPTS_MASK, AICL_HDC_EN | AICL_RERUN_EN))
		errors++;
	charge_off();
	mem_xcp_clear();
	profile_state = "none";
	load_profile();
	ready = true;
	polled = false;
	recovered = false;
	recharge_set_mv = 0;
	cable = cable_told = vbus_is_present();
	pm660_poll();
	read_nom_cap();
	gauge_mark("boot");
	log_printf("battery: pm660 %s, %u mAh (gauge profile %u mAh, %s), %lu%% %lu mV, "
		   "charger %s\n",
		   cell->name, cell->mah, nom_mah, profile_state, reading.percent,
		   reading.voltage_mv, pm660_chg_state(status1));
}

/* fg_esr_timer_config's discharging timers for sleep, as in OPPO's tree. */
static void pm660_asleep(bool a)
{
	asleep = a;
	if (!ready)
		return;
	uint16_t max = a ? ESR_ASLEEP : ESR_AWAKE_MAX, init = a ? ESR_ASLEEP : ESR_AWAKE_INIT;
	const uint8_t b[4] = { (uint8_t)max, (uint8_t)(max >> 8), (uint8_t)init,
			       (uint8_t)(init >> 8) };
	sram_write(SRAM_ESR_DISCH, 0, b, sizeof b);
}

static uint32_t pm660_next_ms(void)
{
	if (!ready)
		return UINT32_MAX;
	return ms_left(poll_t, wait_ms(), time_ms());
}

static uint32_t pm660_percent(void)
{
	return have ? reading.percent : 50;
}

static bool pm660_charging(void)
{
	return ready && pm660_chg_is_charging(pmic_read(CHGR_STATUS_1));
}

static bool pm660_cable(void)
{
	return ready ? cable : vbus_is_present();
}

static bool pm660_cable_irq(void)
{
	bool fired = vbus_take_irq();
	if (fired)
		pm660_poll();
	bool changed = cable != cable_told;
	cable_told = cable;
	return fired || changed;
}

static uint32_t pm660_mv(void)
{
	return have ? reading.voltage_mv : 0;
}

static int32_t pm660_ua(void)
{
	return have ? reading.current_ua : 0;
}

static int32_t pm660_avg_ua(void)
{
	int32_t cc, ua = have ? reading.current_ua : 0;
	uint32_t now = time_ms();
	if (!read_cc(&cc)) {
		avg_have = false;
		return ua;
	}
	if (avg_have && now != avg_t)
		ua = pm660_calc_cc_ua(cc - avg_cc, cc_mah(), now - avg_t);
	avg_cc = cc;
	avg_t = now;
	avg_have = true;
	return ua;
}

static const char *milliamps(int32_t ua)
{
	static char text[16];
	int32_t t = (ua < 0 ? -ua : ua) / 100;
	snprintf(text, sizeof text, "%s%ld.%ld", ua < 0 && t ? "-" : "", t / 10, t % 10);
	return text;
}

static void gauge_restart(say_fn say)
{
	uint32_t ms;
	bool ok = fg_restart(&ms);
	empty_readings = 0;
	empty_doubted = false;
	polled = false;
	pm660_poll();
	gauge_mark("restart");
	avg_have = false;
	say("gauge: restart %s after %lu ms, now %lu%% %lu mV\n", ok ? "done" : "timed out", ms,
	    reading.percent, reading.voltage_mv);
}

/* gauge: a fresh reading and the gauge's own counters, then the charge
 * used since the previous gauge, the last plug or unplug, or boot. */
void pm660_gauge_command(const char *args, say_fn say)
{
	if (!ready) {
		say("gauge: no PM660 gauge\n");
		return;
	}
	if (!strcmp(args, "restart")) {
		gauge_restart(say);
		return;
	}
	if (*args) {
		say("usage: gauge [restart]\n");
		return;
	}
	polled = false;
	pm660_poll();
	uint8_t msoc = 0;
	uint32_t bsoc = 0, cc = 0, ccsw = 0;
	read_soc(&msoc);
	bool b = sram_read(SRAM_BATT_SOC, &bsoc), c = sram_read(SRAM_CC_SOC, &cc),
	     sw = sram_read(SRAM_CC_SOC_SW, &ccsw);
	say("gauge: msoc %02x (%lu%%), batt_soc %08lx%s (%lu.%02lu%%), cc_soc %08lx%s, "
	    "cc_soc_sw %08lx%s, %lu sram errors, %u IMA clears\n",
	    msoc, reading.percent, bsoc, b ? "" : "?", (uint32_t)((uint64_t)bsoc * 100 >> 32),
	    (uint32_t)((uint64_t)bsoc * 10000 >> 32) % 100, cc, c ? "" : "?", ccsw, sw ? "" : "?",
	    sram_errors, ima_clears);
	read_nom_cap();
	say("gauge: %lu mV, %s mA, %s C, cc_soc full %u mAh (%s)\n", reading.voltage_mv,
	    milliamps(reading.current_ua), fmt_decidegrees(reading.decidegrees), cc_mah(),
	    nom_mah ? "gauge profile" : "cell, no profile");
	uint32_t now = time_ms(), ms = now - gauge_t;
	if (c && gauge_have) {
		int32_t d = (int32_t)cc - gauge_cc;
		int64_t nah = -pm660_calc_cc_nah(d, cc_mah());
		say("gauge: since %s %lu s ago, %ld uAh used, %s mA average\n", gauge_since,
		    ms / 1000, (int32_t)(nah / 1000), milliamps(pm660_calc_cc_ua(d, cc_mah(), ms)));
	} else {
		say("gauge: no counter since %s\n", gauge_since);
	}
	gauge_mark("gauge");
}

static const char *pm660_status(void)
{
	static char text[160];
	uint8_t icl = 0, fcc = 0, fv = 0;
	int t = reading.decidegrees;
	spmi_read(MISC_ICL_STATUS, &icl, 1);
	spmi_read(CHGR_FCC, &fcc, 1);
	spmi_read(CHGR_FV, &fv, 1);
	snprintf(text, sizeof text,
		 "usb %u, %s (%02x %02x), %u mA to %u mV, input %u mA; gauge %lu%% %lu mV %ld uA "
		 "%s C%s, %lu errors, %lu sram errors",
		 cable, pm660_chg_state(status1), status1, status2, pm660_calc_fcc_ma(fcc),
		 pm660_calc_fv_mv(fv), pm660_calc_icl_ma(icl), reading.percent, reading.voltage_mv,
		 reading.current_ua, fmt_decidegrees(t), have ? "" : " (no reading)", errors,
		 sram_errors);
	return text;
}

const struct battery_driver battery_pm660 = {
	.init = pm660_init,
	.poll = pm660_poll,
	.get_next_ms = pm660_next_ms,
	.get_percent = pm660_percent,
	.is_charging = pm660_charging,
	.has_cable = pm660_cable,
	.is_on_usb = pm660_cable,
	.cable_irq_init = vbus_irq_init,
	.take_cable_irq = pm660_cable_irq,
	.set_asleep = pm660_asleep,
	.read_mv = pm660_mv,
	.read_ua = pm660_ua,
	.take_avg_ua = pm660_avg_ua,
	.read_status = pm660_status,
};
