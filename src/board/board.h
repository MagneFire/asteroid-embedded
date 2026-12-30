/* What differs from watch to watch, as one table per watch
 * (board/<name>.c); board_detect picks the one the bootloader's device
 * tree names. Pins are TLMM gpio numbers; MPM pins are the MPM's
 * wake-up sources. */
#ifndef BOARD_H
#define BOARD_H
#include <stdbool.h>
#include <stdint.h>
#include "asteroid.h"
#include "lib/ramoops.h"
#include "sensors/wants.h"
#include "device_state.h"

struct dcs_step;
struct touch;
struct max17050_model;
struct max17055_model;
struct stc3117_cell;
struct max17048_cell;
struct pm660_cell;
struct m4_variant;
struct tsl258x_profile;
struct lux_hysteresis;
struct lux_curve;
struct tma525_sysinfo;

/* An I2C device: its bus and, where the SoC routes them by hand, the pins
 * and their function. */
struct board_i2c {
	uint8_t bus, sda, scl, func, addr;
};

/* A cell the fuel gauge knows, told apart by the pack's ID resistor:
 * its default internal resistance and the scale factor in percent at
 * each percentage and temperature. */
struct battery_cell {
	const char *name;
	int id_kohm, rbatt_mohm;
	uint16_t rbatt_sf[31][5];
};

/* The cell's data, as the vendor's battery data: full charge at each
 * temperature and the open circuit voltage at each percentage and
 * temperature; the gauge's cutoff and the low voltage below which it
 * recalculates more often. */
struct board_battery {
	int8_t lut_temp[5];
	uint8_t lut_pc[31];
	uint16_t fcc_mah[5];
	uint16_t ocv_mv[31][5];
	int cutoff_uv, low_uv;
	const struct battery_cell *cells;
	unsigned ncells;
};

struct board_therm {
	int16_t decidegrees, voltage_mv;
};

/* A driver for one kind of chip; a watch without the part has none. */
struct touch_driver {
	bool (*init)(void);
	bool (*poll)(struct touch *touch);
	void (*stats)(uint32_t *attentions, uint32_t *errors);
	/* See touch_suspend. */
	void (*suspend)(bool wakes);
	void (*resume)(void);
	uint32_t (*get_next_ms)(void);
	/* Lets go of the controller for the application processor, or
	 * takes it back. */
	void (*lend)(bool to_ap);
};

struct hub_profile;
struct hub_fix;

/* What a hub's fuel gauge last said about the cell. */
struct gauge_reading {
	uint32_t voltage_mv, percent;
	int32_t current_ua, decidegrees;
	uint32_t read_t; /* time_ms of the reading */
};

/* A barometer reading a hub took on its own, in its own unit, at time_ms
 * of a clock only these readings use, with the step count then. */
struct hub_climb {
	uint32_t time_ms, steps;
	int32_t pressure;
};

struct hub_driver {
	bool (*init)(void);
	void (*poll)(void);
	int (*send)(const uint8_t *data, unsigned len);
	void (*set_time)(void);
	uint32_t (*get_steps)(void);
	/* Steps since local midnight, kept by a hub that counts while the
	 * watch is off; HUB_NONE until it has said. */
	uint32_t (*get_steps_today)(void);
	void (*sync_steps_today)(uint32_t steps);
	/* Sends the steps it holds back now. */
	void (*flush_steps)(void);
	/* See hub_is_holding_steps. */
	bool (*is_holding_steps)(void);
	/* See hub_get_late_steps. */
	uint32_t (*get_late_steps)(void);
	bool (*get_activity)(uint32_t counts[2]);
	void (*set_profile)(const struct hub_profile *profile);
	void (*heart_rate_set_enabled)(bool enabled);
	bool (*has_heart_rate)(void);
	void (*passive_set_enabled)(bool enabled);
	unsigned (*take_passive)(uint32_t *times, uint8_t *bpm, unsigned max);
	uint32_t (*get_heart_rate)(uint8_t *status, unsigned *readings);
	bool (*take_tilt)(void);
	bool (*tilt_set_enabled)(bool enabled);
	void (*accel_set_enabled)(bool enabled);
	bool (*take_accel)(int16_t value[3]);
	/* Replaces the operations above; false if the hub did not take it. */
	bool (*set_sensor)(enum sensor sensor, bool on);
	/* Changes when the hub forgot what it was set to. */
	uint8_t (*generation)(void);
	/* The hub's own wear sensor, for wear_set_enabled. */
	void (*wear_set_enabled)(bool enabled);
	/* See hub_get_on_wrist. */
	int (*get_on_wrist)(void);
	/* See hub_get_heart_contact. */
	int (*get_heart_contact)(void);
	bool (*can_power_collapse)(void);
	/* Around each cluster power-down, when the hub cannot reach the AP. */
	void (*power_collapse)(bool down);
	/* was is what this hub was told last. Never called from an interrupt. */
	void (*device_changed)(struct device_state now, struct device_state was);
	void (*status)(say_fn say);
	/* A register of the hub, written then read, for the console. */
	int (*raw)(uint8_t bank, uint8_t offset, const uint8_t *write_buf, unsigned write_len,
		   uint8_t *read_buf, unsigned read_len);
	int (*power_management)(bool on);
	/* A runtime setting of the driver, for the console; < 0 if it has
	 * no such setting. */
	int (*option)(const char *name, uint32_t value);
	/* Every sensor off, also the step counter, until powered up. */
	void (*power_down)(bool down);
	bool (*gauge)(struct gauge_reading *reading);
	/* Asks the gauge for a reading when one is due, or with now unless
	 * one was just asked for. */
	void (*poll_gauge)(bool now);
	/* Leave the hub showing the time on its own display, before the
	 * watch powers off; false if it surely did not take it on, which
	 * keeps the watch on. */
	bool (*show_timepiece)(void);
	/* Before a reboot or power off. */
	void (*power_off)(void);
	/* A workout for the hub's display while the screen is off: running
	 * with its time so far, distance and calories, or ended. */
	void (*workout)(bool running, uint32_t seconds, uint32_t distance_m, uint32_t kcal);
	/* Heart rate readings the hub logged with the watch off, oldest
	 * first; how many it gave. */
	unsigned (*take_heart_log)(uint32_t *times, uint8_t *bpm, unsigned max);
	/* One of the hub's display modes, for the console; < 0 if refused. */
	int (*set_mode)(unsigned code);
	/* A magnetometer for the Compass app: see hub_compass_set_enabled. */
	void (*compass_set_enabled)(bool enabled);
	int (*get_heading)(float *degrees);
	bool (*gps_set_enabled)(bool enabled);
	unsigned (*take_fixes)(struct hub_fix *fixes, unsigned max);
	/* A barometer for counting floors: see hub_pressure_start. */
	bool (*pressure_start)(void);
	bool (*take_pressure)(int32_t *pressure);
	/* Or the readings it took on its own since asked last, oldest first:
	 * at most max of them, the rest at the next call. */
	unsigned (*take_climbs)(struct hub_climb *climbs, unsigned max);
	/* See hub_is_walking. */
	bool (*is_walking)(void);
	bool own_display;
	/* Tilt has to stay on while awake, to tell lowers from raises. */
	bool tilt_while_awake;
	/* The accelerometer has no samples while the watch is asleep. */
	bool no_accel_asleep;
};

/* A fuel gauge read by the AP, for a charger that does not measure the
 * cell: its start, a reading taken when one is due (or now), the last
 * one, and the watch going to sleep or waking up. */
struct gauge_driver {
	bool (*init)(void);
	void (*poll)(bool now);
	bool (*read)(struct gauge_reading *reading);
	void (*set_asleep)(bool asleep);
	/* Before a reboot or power off. */
	void (*power_off)(void);
	/* The cell's temperature, for a gauge that takes it from the host. */
	void (*host_temp)(int decidegrees);
	/* A full cell's charge shown as 100 %, for a charger that ends the
	 * charge on its own. */
	void (*set_full)(void);
	void (*charging)(bool on);
};

/* A sensor of whether the watch is worn, apart from the hub: its start,
 * which need not reach the chip yet, a reading when one is due, turned
 * on or off (off, the chip stops sensing), the last reading (-1
 * unknown, 0 off the wrist, 1 on it) and lines for the console. */
struct wear_driver {
	bool (*init)(void);
	void (*poll)(void);
	void (*set_enabled)(bool enabled);
	int (*get_on_wrist)(void);
	uint32_t (*get_next_ms)(void);
	void (*status)(say_fn say);
};

struct motor_driver {
	bool (*init)(void);
	void (*set)(bool on);
	/* Lets go of the driver's lines for the application processor,
	 * also of a chip that did not answer, or takes them back and
	 * starts it again: whether it answers then. */
	bool (*lend)(bool to_ap);
	/* Drives the motor lighter for crown ticks, or back at full. */
	void (*light)(bool on);
};

/* A panel lit by a separate chip; level 0 turns it off. Without one the
 * panel takes its brightness over DSI. set_code writes the chip's own
 * brightness code, for a board with backlight_aod_code. */
struct backlight_driver {
	bool (*init)(void);
	void (*set)(uint8_t level);
	void (*set_code)(uint8_t code);
	/* The panel's bias supply, for a chip that also makes it. */
	void (*bias)(bool on);
};

/* The SOP716's options for a move. */
#define HANDS_ACCEL     0x80
#define HANDS_QUEUE     0x40
#define HANDS_FORCE_DIR 0x20
#define HANDS_CCW       0x10
#define HANDS_MOVE_OPTS 0xf0

/* Mechanical hands over the screen, driven by a controller that keeps
 * the time for them: its start, the time to show after the clock was
 * set, the hands moved aside or back to the time, a line for the
 * console, the hands moved to two positions of 0 to 179 there, and a
 * hand (0 minute, 1 hour) turned by steps, that spot then its 12. */
struct hands_driver {
	bool (*init)(void);
	void (*set_time)(void);
	void (*aside)(bool on);
	void (*status)(say_fn say);
	void (*move)(uint8_t minute, uint8_t hour, uint8_t opts);
	void (*move_one)(uint8_t hand, uint8_t pos, uint8_t opts);
	void (*calibrate)(uint8_t hand, bool ccw, uint8_t steps);
};

/* A crown that turns: its start, the counts turned since the last poll,
 * low power with the screen off, and its interrupts and errors. */
struct crown_driver {
	bool (*init)(void);
	int32_t (*poll)(void);
	void (*set_asleep)(bool asleep);
	void (*stats)(uint32_t *irqs, uint32_t *errors);
};

/* A light sensor read in two steps, so the integration can run while
 * something else does: start, then finish, which gives the lux or -1
 * without a reading. keep holds it powered between readings, so that a
 * start has nothing to wait for. command takes the console's light
 * command: with no arguments what went into the last reading. */
struct light_driver {
	bool (*init)(void);
	void (*start)(void);
	int32_t (*finish)(void);
	void (*keep)(bool on);
	void (*command)(const char *args, say_fn say);
};

/* What feeds the battery and how full it is: the charger's setup and
 * upkeep, the state of charge in percent, whether it is charging,
 * whether a cable is in (a plugged-in interrupt comes with take_cable_irq),
 * whether that means USB if it does not always, the cell's voltage and current (positive while discharging, the
 * average since the previous call) and a line for the log. */
struct battery_driver {
	void (*init)(void);
	void (*poll)(void);
	uint32_t (*get_next_ms)(void);
	uint32_t (*get_percent)(void);
	bool (*is_charging)(void);
	bool (*has_cable)(void);
	bool (*is_on_usb)(void);
	void (*cable_irq_init)(void);
	bool (*take_cable_irq)(void);
	void (*set_asleep)(bool asleep);
	uint32_t (*read_mv)(void);
	int32_t (*read_ua)(void);
	int32_t (*take_avg_ua)(void);
	/* Without avg_ua: how old the current_ua reading is, UINT32_MAX for none. */
	uint32_t (*get_ua_age_ms)(void);
	const char *(*read_status)(void);
};

extern const struct battery_driver battery_pmic, battery_pmic_gauge, battery_max17050,
	battery_pmic_max17050, battery_smb231, battery_fan54511, battery_mp2661, battery_adc,
	battery_bcmpmu, battery_pm660, battery_max77836;
extern const struct touch_driver touch_rmi4, touch_it7260, touch_mxt, touch_fts, touch_hx852x,
	touch_tma525, touch_raydium, touch_mms128s;
extern const struct hub_driver hub_stm32, hub_em7184, hub_m4, hub_nanohub, hub_lis3dsh, hub_lsm6ds3,
	hub_lsm6dso, hub_mpu6515, hub_icm40604, hub_em7180, hub_xpro, hub_snshub, hub_ssp, hub_bg;
extern const struct motor_driver motor_drv2605, motor_pm8226, motor_ldo, motor_gp_pwm, motor_aw8624,
	motor_audioh, motor_pm660_erm;
extern const struct bt_driver bt_qca;
extern const struct backlight_driver backlight_lm3535, backlight_lm3530, backlight_lm36272,
	backlight_lm3630a;
extern const struct lux_curve lm3535_aod_curve;
extern const struct light_driver light_tsl2584, light_tsl258x, light_m4, light_nanohub,
	light_al3320, light_bh1721, light_xpro, light_ltr308, light_snshub, light_bg;
extern const struct wear_driver wear_sx932x, wear_pah8011;
extern const struct gauge_driver gauge_stc3117, gauge_bq27421, gauge_max17050, gauge_max17048;
extern const struct hands_driver hands_sop716;
extern const struct crown_driver crown_paj9124, crown_pat9126, crown_bg;
extern const uint8_t fossil_brightness_levels[21][21];

/* A register write: the bits of mask set to value, or with a mask of 0
 * the whole register. */
struct board_reg {
	uint8_t reg, mask, value;
};
extern const struct board_reg fossil_charger_setup[9];

/* A pad whose mux or pull the bootloader's setup is changed in: its
 * offset in the SoC's pad registers and their value. */
struct board_pad {
	uint16_t off, value;
};

/* A microcontroller's pad set at boot: its number, function and the
 * SoC's PAD_* flags; a function of 0xff ends the list. */
struct board_mcu_pad {
	uint8_t pad, func;
	uint16_t flags;
};

/* A register write that puts a chip the firmware leaves alone to sleep:
 * reg = (reg & ~clear) | set, unread when clear is 0xff; then wait_ms
 * and read clear_irq unless it is 0xff. */
struct board_chip_off {
	uint8_t addr, reg, clear, set, wait_ms, clear_irq;
};

struct board {
	const char *name, *compatible;
	/* Pads to set at boot, ended by an offset of 0, for a SoC that
	 * has the pins muxed apart from their use. */
	const struct board_pad *pads;
	const struct board_mcu_pad *mcu_pads;

	/* Chips that keep running across a reset of this SoC, put to
	 * sleep at boot; the list ends with addr 0. */
	struct {
		struct board_i2c i2c;
		const struct board_chip_off *regs;
	} chips_off;

	/* The pads that can wake such a SoC, which a driver names by its
	 * place here where another watch has an MPM pin. */
	const uint16_t *wake_pads;
	uint8_t wake_pad_count;
	/* SMEM's hardware platform, where it is enough to name the watch,
	 * and its subtype, where that tells watches of one SoC apart. */
	uint32_t smem_platform, smem_subtype;
	bool heart_rate;

	struct {
		uint16_t width, height;
		uint16_t height_alt; /* a second size of the same panel, or 0 */
		uint16_t lines;      /* with the porches */
		uint8_t refresh_hz, te_gpio;
		bool flip_ud, round;
		/* An LCD needs no burn-in protection. */
		bool lcd;
		/* The brightness command takes a second byte, sent as 0. */
		bool brightness_wide;
		/* Sleep, wake, display on and idle commands in low power mode,
		 * as the vendor sends them. */
		bool lp_commands;
		/* Every command in low power mode, brightness included. */
		bool lp_all;
		/* Started again from off when TE stops, as the vendor's
		 * kernel does. Needs the on commands. */
		bool te_check;
		/* Automatic brightness levels of the panel's own, 21 curves of
		 * 21 steps, or NULL for the default ones. */
		const uint8_t (*brightness_levels)[21];
		const struct lux_hysteresis *brightness_hysteresis;
		uint8_t aod_auto_percent;
		/* How far from an edge a drag starts from it, 0 for the default. */
		uint8_t edge_px;
		/* For the panel of the first height only. */
		const struct dcs_step *idle_on, *idle_off;
		uint8_t idle_on_n, idle_off_n;
		/* For a panel that keeps its power: commands before each
		 * sleep out, as it can lose them asleep. */
		const struct dcs_step *wake;
		uint8_t wake_n;
		/* Commands before display off, as the vendor sends them. */
		const struct dcs_step *sleep;
		uint8_t sleep_n;
		/* A panel switched off with the screen: its commands from
		 * reset to out of sleep, its reset line, the line that
		 * enables its bias supply and the LDO for its logic, 0 for
		 * one that stays on. A backlight chip with a bias of its own
		 * switches it after the line. */
		const struct dcs_step *power_on_steps;
		uint8_t on_n, reset_gpio, bias_gpio, io_ldo;
		uint32_t io_uv;
		/* The vendor's own order and waits for those lines and the
		 * LDO, in place of the default ones; false if the LDO did not
		 * come on and is off again. */
		bool (*power)(bool enabled);
		/* A panel behind a bridge chip: the bridge's reset line, the
		 * lines that switch its core supply, its I/O supply (low is
		 * on, and the pad of that line) and its memory. */
		uint8_t bridge_reset, bridge_supply, vio_gpio, mem_gpio;
		uint16_t vio_pad;
		/* A panel on SPI: the bus, its chip select and rate, the
		 * data/command line, the lines that switch it on, the
		 * column its picture starts at and the bytes its ID reads.
		 * On DSI the lines are held high from the start. */
		uint8_t spi_bus, spi_cs, spi_mode, dc_gpio, enable_gpio[3];
		/* The line that hands the panel to a microcontroller while
		 * low, for it to show the time with the watch off; 0 for
		 * none. */
		uint8_t lend_gpio;
		uint32_t spi_hz;
		/* The bus's pads, let go of while the application processor
		 * has the panel. */
		uint8_t spi_pads[4];
		uint16_t col_offset;
		uint8_t id[3];
	} panel;

	/* The line that switches a clock the panel's bridge and the USB
	 * PHY share, 0 for none. */
	uint8_t periph_clock_gpio;

	/* The names of the partitions of a disk whose table has none, by
	 * number from 1, "" for one the firmware has no name for. */
	const char *const *part_names;
	uint8_t part_count;
	/* Where firmware files are on the system partition, NULL-ended. */
	const char *const *firmware_dirs;
	const char *firmware_part; /* where they are, "system" if not set */
	const char *userdata_part; /* AsteroidOS's root, "userdata" if not set */

	/* The store's raw partition, "cache" if not set. Used only at exactly this place. */
	struct {
		const char *name;
		uint32_t first, count;
	} store_part;

	struct {
		uint8_t uart, gpio, func, dev_wake, host_wake, reg_on, mpm;
		bool dev_wake_active, host_wake_active;
		/* The chip's I/O supply when the firmware has to switch it, 0 if not. */
		uint8_t ldo;
		uint32_t ldo_uv;
		/* A reset line, low holds the chip in reset, 0 for none. */
		uint8_t reset;
		/* Where the chip's ROM gets its UART rates wrong (it assumes another
		 * crystal), the host rates its 115200 and 3000000 really are; 0 if
		 * they are right. */
		uint32_t rom_baud, rom_fast;
		bool uart_first;
		/* HOST_WAKE low at power up selects SPI, so it gets no pull-down. */
		bool host_wake_strap;
		/* Where the factory wrote the address, as xx:xx:xx:xx:xx:xx
		 * text, if anywhere. */
		const char *addr_part, *addr_path;
		/* Or in the tree the bootloader passes, as linux,bt-dev-address
		 * under /chosen. */
		bool addr_chosen;
		/* Or read by the board from where the factory put it, most
		 * significant byte first; false if it is not there. */
		bool (*addr_read)(uint8_t addr[6]);
		const char *patch;
		/* For a chip bcm.c does not drive itself. Of the fields above
		 * it uses the UART, REG_ON, the MPM pin and the address. */
		const struct bt_driver *driver;
		uint8_t core_on; /* a second enable line, raised after REG_ON */
		uint8_t smps;    /* the PMIC buck that feeds it, 0 for none */
		uint32_t smps_uv;
		const char *fw_part, *nvm; /* where patch and this are paths */
		uint8_t sleep_mode[12];    /* the 0xfc27 parameters */
		bool uart_clk_48m;
		/* The SoC's own WCNSS core instead of a chip. */
		bool wcnss;
		/* Where it is loaded, WCNSS_8009_BASE to WCNSS_8009_END if not
		 * set. */
		uint32_t wcnss_base, wcnss_end;
		const char *wcnss_fw_part, *wcnss_fw_path;
		const char *wcnss_nv_part, *wcnss_nv_path;
	} bt;

	/* The PMIC's interrupt line (power key, charger) as an MPM pin. */
	uint8_t pmic_mpm;
	/* Holding the power key this long resets the watch, as the vendor
	 * sets it; 0 leaves what the bootloader set. */
	uint16_t key_reset_ms;
	/* What the vendor gives the PMIC as the reason of a normal reboot,
	 * if its bootloader needs one: OPPO's does a hard reset without,
	 * and the log is lost. */
	uint8_t pon_reboot_reason;
	/* Any reset but a deliberate one stops in fastboot, so the log in
	 * RAM is still there for the next boot of this firmware instead of
	 * being overwritten by the watch's own system; for a watch still
	 * being brought up. */
	bool crash_to_fastboot;
	/* Where the ramoops of its AsteroidOS kernel is, when that is not
	 * where this log lives: each reset copies the log and any fault
	 * record there, so that pstore under AsteroidOS shows them. Or
	 * where its bootloader's `oem ramoops raw` reads. */
	struct ramoops_layout aos_ramoops;
	/* Where the APQ8009W's carve-outs end, when past HOLE_8009_END: the
	 * RAM up to here is left unmapped, and past the UI heap's start the
	 * heap moves to UI_HEAP_HIGH_BASE. */
	uint32_t hole_end;

	struct {
		uint16_t vdd_max_mv, vdd_safe_mv, vin_min_mv, ibat_max_ma, ibat_safe_ma, iterm_ma;
		/* A cell without a thermistor: the charger's hot and cold
		 * comparators are switched off, or they would stop it. */
		bool no_thermistor;
		/* Above this the charge current is lowered by 200 mA, where
		 * the policy does so; 0 for its default. */
		uint16_t step_down_mv;
	} chg;

	/* The battery current sense resistor. */
	uint32_t rsense_uohm;
	/* USB PHY override registers 0x80-0x83, written after a PHY reset. */
	uint8_t usb_phy_init[4]; /* up to the first 0 */

	/* A USB PHY run by lines alone: high while VBUS is there, its
	 * reset (low holds it), and its two selects of opposite sense. */
	struct {
		uint8_t vbus, resetn, cs, csn;
	} usb_phy;

	/* The PHY's L10 and L20 go off with USB down. */
	bool usb_rails_off;
	/* LDOs the bootloader leaves on that nothing here uses, 0 ends. */
	uint8_t unused_ldos[4];
	/* Lines driven low at boot to keep unused chips off or in reset, 0 ended. */
	uint8_t gpios_low[4];
	const struct board_battery *battery;
	const struct battery_driver *battery_driver;
	/* The cell's thermistor at the PMIC's ADC, in tenths of a degree
	 * against mV and with mV falling, where it is not sturgeon's. */
	const struct board_therm *therm;
	uint8_t therm_n;

	/* The thermistor on a PMIC MPP instead of BATT_THERM: its VADC
	 * channel, the MPP (from 1) and its analog route, and the settling
	 * time code; a channel of 0 for BATT_THERM. */
	struct {
		uint8_t chan, mpp, route, settle;
	} therm_adc;

	/* The battery on an ADC channel: its pad and function, and the
	 * mV a full-scale reading stands for through the divider. */
	struct {
		uint8_t pad, func, channel;
		uint16_t mv_full;
	} battery_adc;

	/* Keys on GPIOs, pressed low: the power key and a second one, 0
	 * for none. */
	uint8_t key_gpio[2];
	/* Pads another chip drives too, kept inputs whatever asks: 0 for
	 * none. */
	uint8_t input_only[4];

	/* A MAX17050 gauge (or the fuel gauge's bus), the wireless pad line (low on the pad), the
	 * receiver's charge output and its termination (high stops charging)
	 * and reduced rate inputs. */
	struct {
		struct board_i2c i2c;
		uint8_t dock, dock_mpm, charge_n, charge_term, charge_rate;
		/* A receiver that pulses the pad line while it does not
		 * charge, and its line that is high while it does. */
		bool dock_pulses;
		uint8_t charging;
		/* Motorola's factory kill: high keeps the battery connected while
		 * USB is in, 0 for a board without it. */
		uint8_t kill_disable;
		/* The cell model to load when the gauge has lost it, and a
		 * MAX17055's. */
		const struct max17050_model *model;
		const struct max17055_model *model_17055;
		/* An STC3117's cell. */
		const struct stc3117_cell *cell;
		/* A PM660's cell. */
		const struct pm660_cell *pm660_cell;
		const struct max17048_cell *cell_17048;
		/* USB power reaches the gauge's side of the cell, so what
		 * it learned with USB in is thrown away when USB goes. */
		bool usb_disturbs;
		/* The gauge's percentages shown as full and empty, 0 for its
		 * own, and a gauge that takes the temperature from the host. */
		uint8_t soc_full, soc_empty;
		bool host_temp;
	} gauge;

	/* Other keys, low while pressed, that do what the power key does,
	 * and whether the PMIC's RESIN input is one. */
	struct {
		uint8_t gpio, mpm;
	} keys[2];

	bool resin_key;

	/* A charger of its own, with the cell's numbers from fuel_gauge or
	 * the hub: its setup, the interrupts enabled
	 * awake and asleep, its input mode and the cell's size. A line held
	 * low for it, 0 for none, and the PMIC's own charger kept off. A
	 * cell measured at ov_mv while charging has its float voltage
	 * lowered to ov_float_mv until the cable goes, 0 for none. With
	 * empty_mv the watch powers off after readings at or below it
	 * instead of at 0 %. */
	struct {
		struct board_i2c i2c;
		uint8_t irq, mpm, suspend;
		const struct board_reg *setup;
		uint8_t setup_n, irqs_awake, irqs_asleep, cmd1;
		uint16_t cell_mah;
		uint8_t hold_low;
		bool pmic_charger_off, cable_from_pmic;
		uint16_t ov_mv, ov_float_mv, empty_mv;
	} charger;
	const struct gauge_driver *fuel_gauge;

	/* Some units of a watch have this controller instead, at alt_addr. */
	const struct touch_driver *touch, *touch_alt;

	struct {
		struct board_i2c i2c;
		uint8_t alt_addr;
		/* The controller's coordinate range, 0 for the driver's. */
		uint16_t range;
		uint8_t irq, reset, mpm;
		/* The LDO a driver switches on for it and its voltage, 0 for none. */
		uint8_t ldo;
		uint32_t ldo_uv;
		/* A second LDO, for the controller's I/O, and a line held high while it is in use. */
		uint8_t ldo_io, power;
		uint32_t ldo_io_uv;
		/* The controller holds this watch's settings for awake
		 * after its reset, instead of the driver's. */
		bool own_settings;
		/* An F12 object wider than this is a palm, 0 for only its
		 * own palm type. */
		uint8_t palm_width;
		/* A line that switches its supply, 0 for none. */
		uint8_t power_gpio;
		/* An RMI4 sensor's large object size register, whose top bit
		 * is then kept, and the size: 0 for the driver's. */
		uint8_t f11_ctrl58, f11_palm_size;
		/* An RMI4 sensor's waits after its supply is on, with reset
		 * low and after reset: 0 for the driver's. */
		uint16_t power_delay_ms, reset_active_ms, reset_delay_ms;
		/* The GPIO controller has no level interrupts: the RMI4
		 * attention line raises one on its falling edge. */
		bool irq_edge;
		/* An RMI4 F11 sensor that reports only a wake gesture
		 * while the screen is off, or sleeps without tap to wake. */
		bool f11_wake_gesture;
		/* The controller's grid when it is not the panel's, scaled
		 * to the panel: 0 for the panel's. */
		uint16_t grid_w, grid_h;
		/* A TMA525 whose records give x before y, as Cypress's driver
		 * reads them. */
		bool x_first;
	} touch_pins;

	const struct hub_driver *hub;

	struct {
		/* An I2C hub (EM7184, M4): the bus and its interrupt. */
		struct board_i2c i2c;
		uint8_t irq;
		/* A UART hub (STM32): the port and its control lines. */
		uint8_t uart, gpio, func, wake_mcu, mcu_wake, reset, boot0, boot1, ap_status,
			mcu_status;
		uint8_t mpm;
		/* A line of the hub's that is kept low. */
		uint8_t hold_low;
		/* A supply the hub needs to start (rinato: for its heart rate sensor), 0 for none. */
		uint8_t ldo;
		uint32_t ldo_uv;
		/* An SPI hub: its QUP and chip select, and the mode lines with
		 * their strobe and the hub's request for them. */
		uint8_t spi, cs, mode_irq, mode_mpm, strobe, mode[4];
		/* An SPI hub paced by lines of its own instead: the one the AP
		 * raises to read, the one the hub raises when it takes a
		 * write, its sensors' supply, and its wrist tilt line with
		 * that line's MPM pin. */
		uint8_t read_sync, write_sync, sensor_power, gesture, gesture_mpm;
		int8_t axes[3];
		/* An SPI hub that asks to send on up_int and is answered on
		 * up_ack, and is asked on dn_int to take a packet, which it
		 * answers on dn_ack. */
		uint8_t up_int, up_ack, dn_int, dn_ack;
		/* Its SWD lines on GPIOs of ours, 0 for none. */
		uint8_t swdclk, swdio;
	} hub_pins;
	/* The AK09918 magnetometer's bus where it is not on chips_off's. */
	struct board_i2c mag_i2c;
	const struct wear_driver *wear;
	struct board_i2c wear_i2c;
	/* Which of the M4 hub's firmwares the watch has. */
	const struct m4_variant *hub_variant;

	/* A heart rate front end on SPI beside the hub: the bus, chip
	 * select and rate, the pads set while it is on (ended by a
	 * function of 0xff), its supply, reset and data ready lines. */
	struct {
		const struct board_mcu_pad *pads;
		uint8_t spi_bus, spi_cs, power, reset, irq;
		uint32_t spi_hz;
		/* One on the hub's I2C bus instead: its address and the line
		 * that powers it down while high. */
		uint8_t addr, power_down_gpio;
		uint8_t touch, touch_mpm;
	} hr_pins;

	const struct backlight_driver *backlight;

	struct {
		struct board_i2c i2c;
		uint8_t enable;
		/* The chip's current code for each level, where the vendor
		 * maps them. */
		const uint16_t *map;
		/* The lines that switch its positive and negative bias. */
		uint8_t bias_p, bias_n;
	} backlight_pins;

	/* The backlight code for the always-on face, 0 for the usual
	 * percentage. */
	uint8_t backlight_aod_code;
	/* NULL for backlight_aod_code alone. */
	const struct lux_curve *aod_curve;
	/* The brightness setting until one is chosen, 0 for 100 per cent. */
	uint8_t brightness_init;
	/* The always-on face is off until chosen. */
	bool aod_off;

	const struct light_driver *light;

	struct {
		struct board_i2c i2c;
		/* The LDO that feeds it and its voltage. */
		uint8_t ldo;
		uint32_t ldo_uv;
		/* TSL2584 lux coefficients for the panel's height and for
		 * height_alt: lux1's channels 0 and 1, then lux2's. */
		uint16_t coeff[2][4];
		/* The TSL258x's size of watch. */
		const struct tsl258x_profile *profile;
		/* A line that holds the sensor in reset while low, 0 for none. */
		uint8_t reset_gpio;
		const char *cal_part, *cal_path;
		uint32_t cal_off;
		uint16_t cal_default;
	} light_pins;

	const struct motor_driver *motor;

	struct {
		struct board_i2c i2c; /* DRV2605 */
		uint8_t trigger, enable;
		uint8_t rated, clamp; /* DRV2605, 0 for sturgeon's */
		uint16_t vib_mv;      /* PMIC vibrator drive */
		uint16_t tick_mv;     /* and for crown ticks, 0 for vib_mv */
		uint8_t tick_ms;      /* a crown tick's length, 0 for 20 ms */
		/* A motor fed by an LDO of its own, and that LDO's voltage. */
		uint8_t ldo;
		uint32_t ldo_uv;
		/* A motor driven by a general purpose clock's duty cycle: its
		 * pin and function, the clock's N and the drive in percent,
		 * from GP0 instead of GP1. */
		uint8_t pwm_gpio, pwm_func, pwm_n, pwm_percent;
		bool pwm_gp0;
	} motor_pins;

	/* The speaker amplifier, addr 0 if there is none. */
	struct board_i2c speaker;

	/* A microcontroller's link to the application processor beside it:
	 * the request and acknowledge lines up to the AP and down from it,
	 * up_int 0 for none. */
	struct {
		uint8_t up_int, up_ack, dn_int, dn_ack;
		/* High while touch and haptics are ours, low while the AP has
		 * them; and a line let go of while the AP has the panel. 0 for
		 * none. */
		uint8_t own_gpio, release_gpio;
	} ap_link;

	/* Low while the BLE radio is on, high otherwise: 0 for none. */
	uint8_t ble_gpio;
	const struct hands_driver *hands;

	/* The hands' controller: its bus, its reset (high holds it), the
	 * line that starts its bootloader and another it keeps low. */
	struct {
		struct board_i2c i2c;
		uint8_t reset, bslen, temp;
	} hands_pins;
	const struct crown_driver *crown;

	/* A crown sensor on SPI (its QUP, pins and their function, chip select)
	 * or I2C, its motion line, and its logic, I/O and LED supplies. */
	struct {
		uint8_t spi, mosi, miso, clk, func, cs;
		struct board_i2c i2c;
		uint8_t irq, mpm, vdd_ldo, vddio_ldo, vld_ldo;
		uint32_t vdd_uv, vddio_uv, vld_uv;
	} crown_pins;
};

/* The charger limits have to land on a register step: 10 mV from 3.24 V
 * for the voltages, 50 mV from 4.0 V for the input minimum and 50 mA for
 * the currents. Each board table checks its own. */
#define BOARD_CHG_CHECK(vdd_max, vdd_safe, vin_min, ibat_max, ibat_safe)                           \
	_Static_assert((vdd_max) >= 3240 && (vdd_max) % 10 == 0 && (vdd_safe) >= (vdd_max) &&      \
			       (vdd_safe) % 10 == 0,                                               \
		       "charger voltage off the 10 mV steps");                                     \
	_Static_assert((vin_min) >= 4000 && (vin_min) % 50 == 0 &&                                 \
			       0x0c + ((vin_min) - 4000) / 50 <= 0x3f,                             \
		       "charger input minimum off the 50 mV steps");                               \
	_Static_assert((ibat_max) % 50 == 0 && (ibat_max) / 50 <= 0x3f && (ibat_safe) % 50 == 0 && \
			       (ibat_safe) / 50 <= 0x3f && (ibat_max) <= (ibat_safe),              \
		       "charger current off the 50 mA steps")

extern const struct board board_sturgeon, board_sparrow, board_smelt, board_catfish, board_minnow,
	board_dory, board_lenok, board_swift, board_narwhal, board_sawfish, board_beluga_mcu,
	board_beluga_mcu_41, board_beluga, board_beluga_41, board_tetra, board_ray, board_firefish,
	board_hoki, board_rinato, board_rinato_neo;
/* The watch this is, set by board_detect before anything uses it. */
extern const struct board *board;
extern const char *board_detected_by;
/* Nothing named the watch and board is only a guess. */
extern bool board_assumed;
/* Picks the watch from what the bootloader passed in r1 and r2. */
void board_detect(uint32_t machtype, const void *fdt);
/* What the bootloader's command line said, as logged; NULL without one. */
const char *boot_get_args(void);
/* The value of a kept key, given with its '='; NULL without one. */
const char *boot_get_arg(const char *key);
#define BOARD_SIZES 2
/* The sizes that a watch with a TMA525 is made in, NULL for only one. */
const struct board *const *board_get_sizes(void);
/* Logs whether the TMA525's resolution agrees with the board picked; the
 * board stays. */
void board_check_touch(const struct tma525_sysinfo *info);
#endif
