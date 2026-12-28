/* Decoding the MAX17050 and MAX17055 fuel gauges' registers, no hardware
 * involved. Both read in the same units; the MAX17055 loads its cell
 * model differently and moves FullCap to 0x35, keeping the reported one
 * at 0x10. */
#ifndef MAX17050_H
#define MAX17050_H
#include <stdbool.h>
#include <stdint.h>

#define MAX17050_STATUS        0x00
#define MAX17050_REPCAP        0x05
#define MAX17050_REPSOC        0x06
#define MAX17050_TEMP          0x08
#define MAX17050_VCELL         0x09
#define MAX17050_CURRENT       0x0a
#define MAX17050_AVGCURRENT    0x0b
#define MAX17050_DEVNAME       0x21
#define MAX17050_DEVNAME_ID    0x00ac
#define MAX17050_REMCAP        0x0f
#define MAX17050_FULLCAP       0x10
#define MAX17050_QRTBL00       0x12
#define MAX17050_FULLSOCTHR    0x13
#define MAX17050_CYCLES        0x17
#define MAX17050_DESIGNCAP     0x18
#define MAX17050_CONFIG        0x1d
#define MAX17050_ICHGTERM      0x1e
#define MAX17050_CONFIG_VER    0x20
#define MAX17050_QRTBL10       0x22
#define MAX17050_FULLCAPNOM    0x23
#define MAX17050_LEARNCFG      0x28
#define MAX17050_FILTERCFG     0x29
#define MAX17050_RELAXCFG      0x2a
#define MAX17050_TGAIN         0x2c
#define MAX17050_TOFF          0x2d
#define MAX17050_QRTBL20       0x32
#define MAX17050_RCOMP0        0x38
#define MAX17050_TEMPCO        0x39
#define MAX17050_QRTBL30       0x42
#define MAX17050_DQACC         0x45
#define MAX17050_DPACC         0x46
#define MAX17050_VFSOC0        0x48
#define MAX17050_QH            0x4d
#define MAX17050_VFSOC0_ENABLE 0x60
#define MAX17050_MLOCK1        0x62
#define MAX17050_MLOCK2        0x63
#define MAX17050_MISCCFG       0x2b
#define MAX17050_VEMPTY        0x3a
#define MAX17050_IAVG_EMPTY    0x36
#define MAX17050_MODEL         0x80
#define MAX17050_VFSOC         0xff

/* The MAX17055's own. */
#define MAX17055_DEVNAME_A     0x4000
#define MAX17055_DEVNAME_B     0x4010
#define MAX17055_TCURVE        0xb9
#define MAX17055_CGAIN         0x2e
#define MAX17055_COFF          0x2f
#define MAX17055_IALRT_TH      0xb4
#define MAX17055_VALRT_TH      0x01
#define MAX17055_TALRT_TH      0x02
#define MAX17055_SALRT_TH      0x03
#define MAX17055_CONFIG2       0xbb
#define MAX17055_SHDN_TIMER    0x3f
#define MAX17055_AT_RATE       0x04
#define MAX17055_HIBCFG        0xba
#define MAX17055_CONVGCFG      0x49
#define MAX17055_FSTAT         0x3d
#define MAX17055_USERMEM1      0x40
#define MAX17055_SOCHOLD       0xd3
#define MAX17055_COMMAND       0x60
#define MAX17055_CONFIG_TEX    (1u << 8)
#define MAX17055_CONFIG2_LDMDL (1u << 5)
#define MAX17055_HIBCFG_ENHIB  (1u << 15)
#define MAX17055_FSTAT_DNR     (1u << 0)
#define MAX17055_MISCCFG_SACFG 0x0003
#define MAX17055_SOFT_WAKEUP   0x0090
/* What the vendor's driver stamps into UserMem1 once it has loaded the
 * model, and its 99 % hold. */
#define MAX17055_VERSION    0x1022
#define MAX17055_SOCHOLD_ON 0x1002

#define MAX17050_MODEL_WORDS   48
#define MAX17050_VFSOC0_UNLOCK 0x0080
#define MAX17050_MLOCK1_UNLOCK 0x0059
#define MAX17050_MLOCK2_UNLOCK 0x00c4
/* Cycles after a fresh model, past which the gauge counts charge rather
 * than following the voltage. */
#define MAX17050_INIT_CYCLES 96
#define MAX17050_DPACC_200   0x0c80

/* The cell model the vendor's driver loads after the gauge lost power:
 * the configuration registers, the capacities in the gauge's units
 * (5 uVh across the sense resistor), the characterisation table and the
 * version it stamps into a spare register. */
struct max17050_model {
	uint16_t config, learn_cfg, filter_cfg, relax_cfg, full_soc_thresh;
	uint16_t design_cap, fullcap, fullcapnom, ichgt_term;
	uint16_t rcomp0, tempco, qrtbl[4], tgain, toff, version;
	/* Written with the configuration where the vendor sets them, 0 to
	 * leave the gauge's own. */
	uint16_t misc_cfg, v_empty, iavg_empty;
	uint16_t cell[MAX17050_MODEL_WORDS];
};

/* A MAX17055's full cell model as the vendor's driver loads it, in the
 * order of its device tree's words. The first group is written before the
 * load where not 0, the cell's numbers after it; the QRTable00 and 10
 * pairs replace the normal ones below -5 C and at -15 C and colder, where
 * not 0. Capacities in 5 uVh across the sense resistor. */
struct max17055_model {
	uint16_t tgain, toff, tcurve, cgain, coff;
	uint16_t ialrt_th, valrt_th, talrt_th, salrt_th, config, config2, shdn_timer;
	uint16_t full_soc_thresh, rep_cap, design_cap, ichgt_term, iavg_empty, v_empty, model_cfg;
	uint16_t at_rate, learn_cfg, filter_cfg, relax_cfg, misc_cfg, hib_cfg, convg_cfg;
	uint16_t rcomp0, tempco, qrtbl[4];
	uint16_t qrtbl_n10[2], qrtbl_n20[2];
	uint16_t cell[MAX17050_MODEL_WORDS];
};

/* The capacity left for a fresh model from the voltage-only state of
 * charge, and the charge accumulator seed, as the vendor's driver sets them. */
uint16_t max17050_calc_remcap(uint16_t vfsoc, uint16_t fullcapnom);
uint16_t max17050_calc_dqacc(uint16_t fullcap);

uint32_t max17050_calc_percent(uint16_t repsoc);
/* Rounded from 1 % up, as the MAX17055's vendor shows it. */
uint32_t max17055_calc_percent(uint16_t repsoc);
bool max17055_is_devname(uint16_t devname);
/* The QRTable00 and 10 for the cell's temperature, NULL for the model's
 * normal ones. */
const uint16_t *max17055_cold_qrtbl(const struct max17055_model *model, int decidegrees);
/* The percentage stretched so that empty reads 0 and full 100, as a
 * vendor that never shows the ends of the gauge's range does; with full
 * not above empty, the gauge's own. */
uint32_t max17050_calc_scaled_percent(uint16_t repsoc, uint8_t full, uint8_t empty);
uint32_t max17050_calc_mv(uint16_t vcell);
/* Positive while discharging, as the battery driver table has it. */
int32_t max17050_calc_ua(uint16_t current, uint32_t rsense_uohm);
/* A capacity or the charge counter in uAh, signed. */
int32_t max17050_calc_uah(uint16_t cap, uint32_t rsense_uohm);
/* The cell's temperature in tenths of a degree. */
int max17050_calc_decidegrees(uint16_t temp);
/* The status register says the gauge lost power and its cell model, or
 * the battery is gone. */
bool max17050_has_lost_model(uint16_t status);
bool max17050_is_battery_missing(uint16_t status);
#endif
