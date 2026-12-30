/* What differs between the Qualcomm chips the image runs on: where each
 * block is and a few of its settings. The registers inside a block are
 * the same on all of them. Addresses are as the firmware sees them: on
 * the APQ8009W and the SDA429W, IO_8009_BASE above the physical one. */
#ifndef CHIP_H
#define CHIP_H
#include <stdbool.h>
#include <stdint.h>

struct qcom_ldo {
	uint8_t ldo;
	uint32_t voltage_uv;
};

/* Offsets from the MDSS base. */
struct qcom_mdp5_blocks {
	uint32_t top, ctl0, vig0, rgb0, dma0, lm0, intf1, pp0, vbif;
};

/* Addresses, 0 for a clock the chip does not have. */
struct qcom_mdss_clocks {
	uint32_t gdscr, ahb, axi, mdp, lut, vsync, pclk0, byte0, esc0, misc_ahb;
};

/* base is 0 for a port that is not used. ahb_vote is a bit of blsp_vote. */
struct qcom_uart {
	uint32_t base, ahb_vote;
	uint16_t irq, cbcr, rcgr;
	uint8_t drive_ma;
};

struct qcom_chip {
	const char *name;
	uint32_t io_offset; /* add to a physical peripheral address */
	uint32_t apcs;      /* GIC, watchdog, CPU clock, SAWs */
	uint32_t qtmr;      /* the memory-mapped timer */
	uint32_t imem, ps_hold, smem, rpm_msg_ram, handoff_lock;
	uint32_t spmi_core, spmi_cnfg, spmi_intr, spmi_chnls, spmi_obsrvr;
	uint32_t tlmm_pins, tlmm_stride, sdc1_pads;
	unsigned gpios;
	uint32_t gcc, gpll0_vote, gpll0_status, gpll0_ready, blsp_vote, blsp_vote_bit, sleep_vote;
	uint32_t gpll0_khz;
	uint32_t qup1;
	uint16_t qup_i2c_rcgr[6], qup_i2c_cbcr[6], qup_spi_rcgr[6], qup_spi_cbcr[6], qup_bcr[6];
	struct qcom_uart uarts[6]; /* by port from 1, the second BLSP's after the first's */
	uint8_t uart2_pins[4], uart2_funcs[4]; /* TX, RX, CTS, RFR when not in a row */
	uint32_t sdcc1;
	uint32_t sdcc1_apps_cbcr, sdcc1_ahb_cbcr, sdcc1_rcgr;

	struct qcom_ldo emmc_vcc, emmc_vccq; /* on the PM8226 or PM8916 */

	uint32_t usb, usb_bcr, usb_system_cbcr, usb_ahb_cbcr, usb_system_rcgr, usb_phy_bcr,
		usb_bridge_bcr;
	uint32_t usb_phy_csr, usb_phy_cfg_cbcr; /* the Femto PHY's own registers, or 0 */
	uint32_t dsi;
	uint32_t mdp3; /* 0 with the MDP5 */
	uint32_t mdp5; /* the MDSS, 0 with the MDP3 */
	struct qcom_mdp5_blocks mdp5_blocks;
	struct qcom_mdss_clocks mdss_clocks;
	uint32_t mmss_misc;
	uint16_t dsi_clamp, dsi_phy_reset; /* offsets from mmss_misc */
	uint32_t gpu;                      /* 0 if the firmware does not drive it */
	uint32_t fb_size, ui_layers, screenshot;
	bool cnoc;               /* has the RPM's CNOC bus clock */
	bool sysmmnoc;           /* has a multimedia bus clock in the CNOC's place */
	bool imem_dload;         /* download-mode cookies in IMEM */
	bool pon_restart_reason; /* the bootloader reads it from the PMIC */
	bool rtc_read_only;      /* the PMIC RTC is not ours to write */
	uint8_t only_smps;       /* the one PMIC rail that may be voted on, 0 for all */
	uint32_t tcsr_boot_misc; /* download-mode flag for a TZ without the call, physical */
};

extern const struct qcom_chip chip_8026, chip_8009, chip_429;
extern const struct qcom_chip *chip;
void chip_init(void);

static inline bool chip_is_429(void)
{
	return chip == &chip_429;
}

#endif
