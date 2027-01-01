/* The Qualcomm register map used by the firmware. Blocks that move
 * between the chips are in the chip table; the MMSS clock controller and
 * these DSI PLL and PHY registers are the APQ8026's only. */
#ifndef SOC_H
#define SOC_H
#include "memmap.h"

#define SOC_DISPLAY_RELEASE 1
/* adb files for MCU images: two 1 MiB buffers. */
#define SOC_ADB_BIG_FILES 2
#define SOC_MCU_SWD       1
#define SOC_PM660         1
#define MIDR_PART_A53     0xd03
#ifndef __ASSEMBLER__
#include "chip.h"
#endif

#define APCS_BASE        (chip->apcs)
#define GICD_BASE        (APCS_BASE + 0x00000)
#define GICC_BASE        (APCS_BASE + 0x02000)
#define APCS_IPC         (APCS_BASE + 0x11008)
#define APCS_A7_CMD_RCGR (APCS_BASE + 0x11050)
#define APCS_A7_CFG_RCGR (APCS_BASE + 0x11054)
#define SAW_L2           (APCS_BASE + 0x12000)
#define A7_PLL_BASE      (APCS_BASE + 0x16000)
#define APCS_WDT_BASE    (APCS_BASE + 0x17000)
#define QTMR_CTL         (chip->qtmr)
#define QTMR_FRAME0      (chip->qtmr + 0x1000)
#define APCS_ACC(cpu)    (APCS_BASE + 0x88000 + (cpu) * 0x10000)
#define SAW_CPU0         (APCS_BASE + 0x89000)
#define SLEEP_CLK_HZ     32768u
#define PSCI_CPU_SUSPEND 0x84000001

#define GCC(off) (chip->gcc + (off))
/* The power domains of the Adreno 504. */
#define GCC_OXILI_GX GCC(0x5901c)
#define GCC_OXILI_CX GCC(0x59044)

#define IMEM_BASE           (chip->imem)
#define IMEM_DLOAD_MAGIC    (IMEM_BASE + 0x000)
#define IMEM_EDLOAD_MAGIC   (IMEM_BASE + 0xfe0)
#define IMEM_RESTART_REASON (IMEM_BASE + 0x65c)

#define MPM2_PS_HOLD (chip->ps_hold)

#define SPMI_ARB_VERSION (chip->spmi_core)
#define SPMI_ARB_CHNL(n) (chip->spmi_core + 0x800 + (n) * 0x80)
#define SPMI_INTR        (chip->spmi_intr)
#define SPMI_CNFG        (chip->spmi_cnfg)
#define IRQ_SPMI_PERIPH  (32 + 190)
#define SPMI_CMD         0x00
#define SPMI_CONFIG      0x04
#define SPMI_STATUS      0x08
#define SPMI_WDATA0      0x10
#define SPMI_WDATA1      0x14
#define SPMI_RDATA0      0x18
#define SPMI_RDATA1      0x1c
#define SPMI_RDATA2      0x20

#define MMSS_CC_BASE          0xfd8c0000u
#define MDP_GDSCR             (chip->mdss_clocks.gdscr)
#define MDP_GDSCR_PWR_ON      BIT(31)
#define MDSS_AHB_CBCR         (chip->mdss_clocks.ahb)
#define MMSS_MISC_AHB_CBCR    (chip->mdss_clocks.misc_ahb)
#define MDSS_AXI_CBCR         (chip->mdss_clocks.axi)
#define MDSS_PCLK0_CBCR       (chip->mdss_clocks.pclk0)
#define MDSS_MDP_CBCR         (chip->mdss_clocks.mdp)
#define MDSS_MDP_LUT_CBCR     (chip->mdss_clocks.lut)
#define MDSS_VSYNC_CBCR       (chip->mdss_clocks.vsync)
#define MDSS_BYTE0_CBCR       (chip->mdss_clocks.byte0)
#define MDSS_ESC0_CBCR        (chip->mdss_clocks.esc0)
#define MDP5_BLOCK(block)     (chip->mdp5 + chip->mdp5_blocks.block)
#define MDP_HW_REV            (MDP5_BLOCK(top) + 0x00)
#define MDP_INTR_EN           (MDP5_BLOCK(top) + 0x10)
#define MDP_INTR_STATUS       (MDP5_BLOCK(top) + 0x14)
#define MDP_INTR_CLEAR        (MDP5_BLOCK(top) + 0x18)
#define MDP_INTR_PP0_DONE     BIT(8)
#define MDP_INTR_PP0_RD_PTR   BIT(12)
#define MDP_CTL0              MDP5_BLOCK(ctl0)
#define CTL_LAYER0            0x00
#define CTL_TOP               0x14
#define CTL_FLUSH             0x18
#define CTL_START             0x1c
#define MDP_PIPE_VIG0         MDP5_BLOCK(vig0)
#define MDP_PIPE_RGB0         MDP5_BLOCK(rgb0)
#define MDP_PIPE_DMA0         MDP5_BLOCK(dma0)
#define PIPE_SRC_SIZE         0x00
#define PIPE_SRC_IMG_SIZE     0x04
#define PIPE_SRC_XY           0x08
#define PIPE_OUT_SIZE         0x0c
#define PIPE_OUT_XY           0x10
#define PIPE_SRC0_ADDR        0x14
#define PIPE_SRC_YSTRIDE      0x24
#define PIPE_SRC_FORMAT       0x30
#define PIPE_SRC_UNPACK       0x34
#define PIPE_SRC_OP_MODE      0x38
#define PIPE_FLIP_LR          BIT(13)
#define PIPE_FLIP_UD          BIT(14)
#define CTL_FLUSH_VIG0        BIT(0)
#define CTL_FLUSH_RGB0        BIT(3)
#define CTL_FLUSH_LM0         BIT(6)
#define CTL_FLUSH_DMA0        BIT(11)
#define CTL_FLUSH_CTL         BIT(17)
#define CTL_LAYER_VIG0_SHIFT  0
#define CTL_LAYER_RGB0_SHIFT  9
#define CTL_LAYER_DMA0_SHIFT  18
#define CTL_LAYER_STAGE_MASK  7u
#define CTL_LAYER_STAGE1      1u
#define MDP_INTF1             MDP5_BLOCK(intf1)
#define MDP_INTF_SEL          (MDP5_BLOCK(top) + 0x04)
#define MDP_INTF_SEL_DSI      (1 << 8)
#define MDP_LM0               MDP5_BLOCK(lm0)
#define LM_OUT_SIZE           0x04
#define LM_BLEND(stage)       (0x20 + (stage) * 0x30)
#define LM_BLEND_OP_FG_CONST  0x100
#define LM_BLEND_FG_ALPHA     0x04
#define MDP_PP0               MDP5_BLOCK(pp0)
#define PP_TEAR_CHECK_EN      0x00
#define PP_SYNC_CONFIG_VSYNC  0x04
#define PP_SYNC_CONFIG_HEIGHT 0x08
#define PP_VSYNC_INIT_VAL     0x10
#define PP_SYNC_THRESH        0x18
#define PP_START_POS          0x1c
#define PP_RD_PTR_IRQ         0x20
#define PP_AUTOREFRESH_CONFIG 0x30
#define PP_AUTOREFRESH_EN     BIT(31)
#define PP_VSYNC_COUNTER_EN   BIT(19)
#define PP_VSYNC_IN_EN        BIT(20)

#define TLMM_GPIO_CFG(n) (chip->tlmm_pins + (n) * chip->tlmm_stride)
#define TLMM_GPIO_IO(n)  (TLMM_GPIO_CFG(n) + 4)

#define MMSS_MISC_BASE              (chip->mmss_misc)
#define MMSS_DSI_CLAMP              (MMSS_MISC_BASE + chip->dsi_clamp)
#define MMSS_DSI_PHY_RESET          (MMSS_MISC_BASE + chip->dsi_phy_reset)
#define DSI0_BASE                   (chip->dsi)
#define DSI_HW_REV                  (DSI0_BASE + 0x000)
#define DSI_CTRL                    (DSI0_BASE + 0x004)
#define DSI_STATUS                  (DSI0_BASE + 0x008)
#define DSI_STATUS_MDP_BUSY         BIT(2)
#define DSI_FIFO_STATUS             (DSI0_BASE + 0x00c)
#define DSI_DMA_CMD_OFFSET          (DSI0_BASE + 0x048)
#define DSI_DMA_CMD_LENGTH          (DSI0_BASE + 0x04c)
#define DSI_CMD_MODE_DMA_CTRL       (DSI0_BASE + 0x03c)
#define DSI_CMD_MODE_DMA_SW_TRIGGER (DSI0_BASE + 0x090)
#define DSI_INT_CTRL                (DSI0_BASE + 0x110)
#define DSI_SOFT_RESET              (DSI0_BASE + 0x118)
#define DSI_CLK_CTRL                (DSI0_BASE + 0x11c)
#define DSI_CLK_STATUS              (DSI0_BASE + 0x120)
#define DSI_CLK_STATUS_PLL_UNLOCKED BIT(16)
#define DSI_LANE_STATUS             (DSI0_BASE + 0x0a8)
#define DSI_LANE_CTRL               (DSI0_BASE + 0x0ac)
#define DSI_LANE_SWAP               (DSI0_BASE + 0x0b0)
#define DSI_DLN0_PHY_ERR            (DSI0_BASE + 0x0b4)
#define DSI_PLL_GLB_CFG             0xfd922a20u
#define DSI_PLL_LKDET_CFG2          0xfd922a64u
#define DSI_PLL_TEST_CFG            0xfd922a68u
#define DSI_PLL_STATUS              0xfd922ac0u
#define DSI_PHY_CTRL_0              0xfd922c70u
#define DSI_PHY_REGULATOR_CTRL_6    0xfd922d98u

#define USB_HS_BASE                (chip->usb)
#define USB_SBUSCFG                (USB_HS_BASE + 0x090)
#define USB_AHB_MODE               (USB_HS_BASE + 0x098)
#define USB_GENCONFIG_2            (USB_HS_BASE + 0x0a0)
#define USB_USBCMD                 (USB_HS_BASE + 0x140)
#define USB_ULPI_VIEWPORT          (USB_HS_BASE + 0x170)
#define USB_PORTSC                 (USB_HS_BASE + 0x184)
#define USB_PHY_CTRL               (USB_HS_BASE + 0x240)
#define USB_USBMODE                (USB_HS_BASE + 0x1a8)
#define GCC_USB_HS_BCR             GCC(chip->usb_bcr)
#define GCC_USB_HS_SYSTEM_CBCR     GCC(chip->usb_system_cbcr)
#define GCC_USB_HS_AHB_CBCR        GCC(chip->usb_ahb_cbcr)
#define GCC_USB_HS_SYSTEM_CMD_RCGR GCC(chip->usb_system_rcgr)
#define IRQ_USB_HS                 (32 + 134)
#define USB_IRQ                    IRQ_USB_HS

#define IRQ_PPI_TIMER_S 18
#define IRQ_PPI_TIMER   19
#define IRQ_PPI_VTIMER  20
#define IRQ_WDT_BARK    (32 + 3)

/* The log region as what reads it after a reset expects it, fault
 * records first, then the console ring: on the APQ8026 the bootloader's
 * dump command, on the APQ8009W the ramoops of its AsteroidOS kernel,
 * which takes the whole section (190 records of 4 KiB, the console, then
 * its ftrace and pmsg zones). */
#define RAMOOPS_RECORD_MAX   0x2000u
#define RAMOOPS_RECORD_SIZE  (phys_offset ? 0x1000u : RAMOOPS_RECORD_MAX)
#define RAMOOPS_CONSOLE_SIZE 0x40000u
#define RAMOOPS_RECORD_BASE  (phys_offset ? RAMOOPS_BASE & ~0xfffffu : RAMOOPS_BASE)
#define RAMOOPS_CONSOLE_BASE                                                                       \
	(phys_offset ? (RAMOOPS_BASE & ~0xfffffu) + 0xbe000u :                                     \
		       RAMOOPS_BASE + (RAMOOPS_SIZE - RAMOOPS_CONSOLE_SIZE) / RAMOOPS_RECORD_MAX * \
					      RAMOOPS_RECORD_MAX)
/* The last record holds the boot stage, so Linux shows it too. */
#define RAMOOPS_STAGE_BASE (RAMOOPS_CONSOLE_BASE - RAMOOPS_RECORD_SIZE)

#define GPIO_COUNT      (chip->gpios)
#define PMIC_ADDR_MAX   0xfffffu
#define PMIC_VADC       1
#define UI_LAYER_BASE   (chip->ui_layers)
#define SCREENSHOT_BASE (chip->screenshot)
#define UI_HEAP_HIGH    (board->hole_end > UI_HEAP_BASE)
#define UI_HEAP_START \
	(UI_HEAP_HIGH ? UI_HEAP_HIGH_BASE : board->bt.wcnss ? WCNSS_8009_END : UI_HEAP_BASE)
#define UI_HEAP_END ((UI_HEAP_HIGH ? UI_HEAP_HIGH_BASE : UI_HEAP_BASE) + UI_HEAP_SIZE)
#define WDT_MAX_MS  (0x0fffffffu / SLEEP_CLK_HZ * 1000u) /* about 2.3 hours */

#ifndef __ASSEMBLER__
void cpu_resume(void);
uint64_t timer_read_deadline(void);
extern uint32_t suspend_handoff_lock;
uint32_t gic_cpu_save(void);
void gic_cpu_restore(uint32_t ppis);
void spmi_init(void);
uint32_t spmi_get_version(void);
int spmi_read(uint32_t addr, uint8_t *buf, unsigned len);
int spmi_write(uint32_t addr, const uint8_t *buf, unsigned len);
int spmi_find_apid(uint32_t sid, uint32_t periph);
void spmi_irq_enable(int apid);
void spmi_irq_disable(int apid);
uint32_t spmi_read_irq_status(int apid);
void spmi_irq_clear(int apid, uint32_t bits);
/* Stops the block and its clock, for a bus the secure world uses too.
 * spi_init takes it back. */
void spi_release(unsigned qup);
void pmic_init(void);

enum pmic_model {
	PMIC_UNKNOWN,
	PMIC_PM8226,
	PMIC_PM8916,
	PMIC_PM660
};

/* The PMIC is a PM660 rather than a PM8226 or PM8916, once pmic_init ran. */
bool pmic_is_pm660(void);
/* Its ID was read and is one of those: rail votes need it. */
bool pmic_is_known(void);
/* The next PS_HOLD drop powers off instead of resetting. */
bool pmic_is_power_off_armed(void);
/* The next PS_HOLD drop also resets the PMIC, and DRAM is lost. */
void pmic_arm_hard_reset(void);
int pmic_arm_watchdog(uint8_t seconds) __attribute__((warn_unused_result));
/* Adds what the bootloader says to the PMIC's boot reason. */
void boot_reason_add(const char *text);
uint32_t pmic_measure_battery_mv(void);
int pmic_measure_vadc_raw(uint8_t chan, uint8_t settle);
int pmic_measure_iadc_gain(void);
const char *pmic_read_charger_status(void);
bool pmic_is_charging(void);

enum {
	BAT_DISCHARGING,
	BAT_CHARGING,
	BAT_FULL
};

int pmic_read_battery_status(void);
/* Positive while the battery discharges; 0 or a negative errno. */
int pmic_measure_battery_ua(int32_t *battery_ua) __attribute__((warn_unused_result));
int32_t pmic_take_battery_avg_ua(void) __attribute__((warn_unused_result));
void pmic_iadc_trim(void);
void pm660_gauge_command(const char *args, say_fn say);
void pmic_charger_configure(void);
/* soc is the state of charge the charger resumes by. */
void pmic_charger_poll(uint32_t soc);
/* Charging held off whatever the charger's own state, for a cell too
 * hot or too cold, or with no temperature to go by. */
void pmic_charger_inhibit(bool on);
/* The charge voltage and current in place of the board's, 0 for its own. */
void pmic_charger_limits(uint16_t vdd_mv, uint16_t ibat_ma);
/* False while the charger's setup could not turn the thermistor's bias on:
 * it reads as far too hot without. */
bool pmic_has_therm_bias(void);
/* The battery thermistor in tenths of a degree; false if unread. */
bool pmic_measure_battery_temp(int *decidegrees);
#define RPM_LDOA 0x616f646cu
#define RPM_SMPA 0x61706d73u
#define RPM_VSA  0x00617376u

static inline bool chip_can_vote_rail(uint32_t type, uint32_t rail)
{
	return !chip->only_smps || (type == RPM_SMPA && rail == chip->only_smps);
}

bool rpm_init(void);
uint32_t smem_read_hw_platform(void);
uint32_t smem_read_hw_subtype(void);
int rpm_request(uint32_t type, uint32_t id, const uint32_t *kvp, unsigned nkvp);
int rpm_regulator_enable(uint32_t type, uint32_t regulator);
int rpm_regulator_disable(uint32_t type, uint32_t regulator);
int rpm_regulator_voltage(uint32_t type, uint32_t id, uint32_t voltage_uv);
int rpm_regulator_sleep_enable(uint32_t type, uint32_t regulator);
int rpm_regulator_load(uint32_t id, uint32_t current_ma, bool high);
/* In both the active and the sleep set. */
int rpm_smps_enable(uint32_t smps, uint32_t voltage_uv, uint32_t load_ma)
	__attribute__((warn_unused_result));
int rpm_smps_disable(uint32_t smps) __attribute__((warn_unused_result));
void rpm_sleep_votes(void);
/* The SDA429W's rails at retention while the whole system sleeps, and at
 * their turbo level from now on while it is awake. */
void rpm_system_sleep_votes(void);
/* Those votes are in force, and no request is without its answer. */
bool rpm_can_collapse_system(void);
void rpm_unused_rails_off(void);
void rpm_bus_votes(void);
void dload_clear(void);
void timer_stop(void);
/* What the bootloader passed on. */
uint32_t boot_get_machtype(void);
const void *boot_get_tree(void);
int scm_wdog_debug_disable(void);
/* PSCI, on the SDA429W only: these return if the secure world refuses. */
void scm_psci_reset(void);
void scm_psci_power_off(void);
/* The version, major in the upper half, and a function's feature bits, or
 * PSCI's negative error. */
int scm_psci_version(void);
int scm_psci_features(uint32_t function);
int scm_restore_sec_cfg(uint32_t device, uint32_t bank) __attribute__((warn_unused_result));
int scm_set_boot_addr(uint32_t phys, uint32_t cpus, bool warm) __attribute__((warn_unused_result));
int scm_pas_init_image(uint32_t pas_id, uint32_t metadata_phys) __attribute__((warn_unused_result));
int scm_pas_mem_setup(uint32_t pas_id, uint32_t start_phys, uint32_t size)
	__attribute__((warn_unused_result));
int scm_pas_auth_and_reset(uint32_t pas_id) __attribute__((warn_unused_result));
int scm_pas_shutdown(uint32_t pas_id) __attribute__((warn_unused_result));
/* A loader call timed out: no more of them until a reboot. */
bool scm_is_pas_stuck(void);
/* The WCNSS bring-up, one console command at a time. */
#define SOC_WCNSS 1
void wcnss_command(const char *args, say_fn say);
int wcnss_bt_start(void) __attribute__((warn_unused_result));
void wcnss_bt_stop(void);
/* The core too, which wcnss_bt_stop keeps running for the next start.
 * False if it may still be running. */
bool wcnss_stop(void) __attribute__((warn_unused_result));
bool wcnss_bt_is_running(void);
/* Running, or a start without Bluetooth still finishing. */
bool wcnss_bt_is_busy(void);
#endif

#endif
