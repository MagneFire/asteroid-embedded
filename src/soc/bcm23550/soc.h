/* BCM23550 register map used by the firmware. */
#ifndef SOC_H
#define SOC_H
#include "memmap.h"

#define UI_HEAP_START UI_HEAP_BASE
#define UI_HEAP_END   (UI_HEAP_BASE + UI_HEAP_SIZE)

#define GICD_BASE 0x3fe21000u
#define CDC_BASE  0x3fe0e000u
#define GICC_BASE 0x3fe22000u

/* Clock managers, each with its reset manager. Both take the key in
 * their first register before any other write. */
#define ROOT_CCU_BASE      0x35001000u
#define ROOT_RST_BASE      0x35001f00u
#define KHUBAON_CCU_BASE   0x35002000u
#define KHUBAON_RST_BASE   0x35002f00u
#define KHUB_CCU_BASE      0x34000000u
#define KHUB_RST_BASE      0x34000f00u
#define KPM_CCU_BASE       0x3f001000u
#define KPM_RST_BASE       0x3f001f00u
#define KPS_CCU_BASE       0x3e011000u
#define KPS_RST_BASE       0x3e011f00u
#define KPROC_CCU_BASE     0x3fe00000u
#define KPROC_RST_BASE     0x3fe00f00u
#define MM_CCU_BASE        0x3c000000u
#define MM_RST_BASE        0x3c000f00u
#define BMDM_CCU_BASE      0x3a055000u
#define DSP_CCU_BASE       0x3a056000u
#define CCU_WR_ACCESS_KEY  0x00a5a501u
#define CCU_WR_ACCESS_LOCK 0x00a5a500u

#define GPIO_BASE      0x35003000u
#define GPIO_COUNT     128u
#define CHIPREG_BASE   0x35004000u
#define PADCTRL_BASE   0x35004800u
#define HUB_TIMER_BASE 0x35006000u
#define SECWD_BASE     0x3500c000u
#define PMU_BSC_BASE   0x3500d000u
#define PWRMGR_BASE    0x35010000u
#define AUDIOH_BASE    0x35020000u
#define MM_TECTL_BASE  0x3c002000u
#define MM_CFG_BASE    0x3c004000u
#define AXIPV_BASE     0x3c006000u
#define V3D_BASE       0x3c00b000u
#define DSI0_BASE      0x3c200000u
#define UARTB_BASE     0x3e000000u
#define UARTB2_BASE    0x3e001000u
#define UARTB3_BASE    0x3e002000u
#define BSC1_BASE      0x3e016000u
#define BSC2_BASE      0x3e017000u
#define BSC3_BASE      0x3e018000u
#define BSC4_BASE      0x3e01c000u
#define PWMC_BASE      0x3e01a000u
#define DWC2_BASE      0x3f120000u
#define HSOTGCTRL_BASE 0x3f130000u
#define SDIO2_BASE     0x3f190000u /* the eMMC */
#define SDIO3_BASE     0x3f1a0000u /* the Wi-Fi chip, kept off */

/* The power manager's event slots, its hold on the power islands and
 * the voltages they get. */
#define PWRMGR_EVENT(id)         (PWRMGR_BASE + 4u * (id))
#define EV_MODEM_VREQ            109u
#define PWRMGR_PI_DEFAULT_STATE  (PWRMGR_BASE + 0x4024u)
#define PI_OVR_MODEM             BIT(6)
#define PWRMGR_PI_VOLTAGE_ACTUAL (PWRMGR_BASE + 0x41bcu)

/* What u-boot does after a reset: SRAM that survives it holds the magic
 * and a reason. Without a new reason it takes the ramdump path. */
#define S1_RESTART_BASE    0x34051fe0u
#define S1_RESTART_MAGIC   0xdeadbeefu
#define S1_REASON_FASTBOOT 0x77665500u
#define S1_REASON_NORMAL   0x77665501u
#define S1_REASON_RECOVERY 0x6f656d46u

#define IRQ_HUB_TIMER0   39u
#define IRQ_HUB_TIMER1   38u
#define IRQ_PMU_BSC      46u
#define IRQ_PWR_MGR      47u
#define IRQ_USB_OTG      79u
#define USB_IRQ          IRQ_USB_OTG
#define IRQ_UARTB3       97u
#define IRQ_UARTB2       98u
#define IRQ_UARTB        99u
#define IRQ_SDIO3        106u
#define IRQ_SDIO2        108u
#define IRQ_BSC2         134u
#define IRQ_BSC1         135u
#define IRQ_GPIO0        138u
#define IRQ_GPIO1        147u
#define IRQ_GPIO2        146u
#define IRQ_GPIO3        145u
#define IRQ_HSOTG_WAKEUP 160u
#define IRQ_V3D          180u
#define IRQ_DSI0         186u
#define IRQ_BSC3         201u
#define IRQ_BSC4         202u
#define IRQ_AXIPV        211u
#define IRQ_TMON         215u

#define SLEEP_CLK_HZ 32768u

/* The log region: the console ring, then the fault record and the boot
 * stage. */
#define RAMOOPS_CONSOLE_BASE RAMOOPS_BASE
#define RAMOOPS_CONSOLE_SIZE 0x10000u
#define RAMOOPS_RECORD_BASE  (RAMOOPS_BASE + RAMOOPS_CONSOLE_SIZE)
#define RAMOOPS_RECORD_SIZE  0x1000u
#define RAMOOPS_RECORD_MAX   RAMOOPS_RECORD_SIZE
#define RAMOOPS_STAGE_BASE   (RAMOOPS_RECORD_BASE + RAMOOPS_RECORD_SIZE)

/* Memory the boot ROM leaves to the platform. Its secure side takes the
 * arguments of a call from the first block and those of full dormant
 * from the second, and logs to a page of DRAM. */
#define SEC_BOUNCE_BASE  0x3404e000u
#define SEC_BUFFER_BASE  0x3404e400u
#define SEC_API_PARAMS   0x280u
#define SEC_LOG_BASE     (RAMOOPS_BASE + RAMOOPS_SIZE - SEC_LOG_SIZE)
#define SEC_LOG_SIZE     0x1000u
#define DORMANT_CTX_SIZE 64

/* The BCM59054's two register maps: bit 8 picks map 1. */
#define PMIC_ADDR_MAX 0x1ffu
/* The watchdog counts 32 bits of the 32 kHz clock. */
#define WDT_MAX_MS (0xffffffffu / SLEEP_CLK_HZ * 1000u)

#ifndef __ASSEMBLER__
void ccu_unlock(uint32_t ccu);
void ccu_lock(uint32_t ccu);
/* A gate on or off and its status awaited: false if it did not follow. */
bool ccu_gate(uint32_t ccu, uint32_t reg_off, uint32_t en_bit, uint32_t stpr_bit, bool on);
/* A peripheral's bit in a policy mask: false if the policy change did
 * not finish. */
bool ccu_policy_mask(uint32_t ccu, uint32_t mask_off, uint32_t bit, bool on);
void ccu_div_trigger(uint32_t ccu, uint32_t trig_off, uint32_t bit);
void rst_pulse(uint32_t rst_base, uint32_t reg_off, uint32_t bit, uint32_t hold_us);
void rst_assert(uint32_t rst_base, uint32_t reg_off, uint32_t bit, bool hold_in_reset);
void cpu_clock_policy_sync(void);
void cpu_clock_freq_volt(void);
/* The vendor's voltage entries for another manager: false if they did
 * not load. Its island has to be on. */
bool ccu_freq_volt(uint32_t ccu);
bool pwrmgr_set_mm_active(bool active);
bool pwrmgr_set_mm_v3d(bool active);
#define PLL1_8PH_MM   BIT(0)
#define PLL1_8PH_EMMC BIT(1)
/* A user of PLL1's 8-phase output; it stops when the last one goes. */
void pll1_8phase(uint32_t user, bool on);
/* Before any reset: the ROM is not to take it for a wake from dormant. */
void cpu_idle_reset(void);
#define SOC_IDLE_STATUS 1
/* `idle` with no level: the level, the cores and how dormant went. */
void cpu_idle_status(say_fn say);
/* The root clock's share of deep idle since the last call, in tenths of
 * a percent, UINT32_MAX if none: a crystal left on shows here. */
#define SOC_ROOT_ON 1
uint32_t cpu_idle_take_root_share(void) __attribute__((warn_unused_result));
void cpu_idle_clear_root_share(void);

#define SOC_MODEM 1

enum modem_state {
	MODEM_OFF,
	MODEM_LEFT,
	MODEM_PARKED,
	MODEM_RUNNING
};
/* Parks or starts the modem u-boot left waiting, as the key store says. */
enum modem_state modem_boot(void);
/* Started, and its island still powered: modem space can be read. */
bool modem_island_is_on(void);
/* Parks the running CP where it is, as a boot that parks it would
 * leave it; crashed counts it towards parking from the next boot. */
void modem_crash_park(void);
/* The AP's side of a parked modem, as cpu_idle_init sets it at boot. */
void cpu_idle_modem_parked(void);
void modem_command(const char *args, say_fn say);
/* The AP's half of the modem's shared memory (ipc.c), brought up once
 * the started CP has published its own. */
void ipc_start(void);
/* Stops talking to the CP: its interrupt masked, nothing polled. */
void ipc_stop(void);
void ipc_status(say_fn say);
/* The IPC endpoints the AP hears: CAPI2 and the CP's log. */
#define EP_CAPI2_AP 1u
#define EP_CP_LOG   5u
/* A message for the CP's CAPI2 endpoint behind its four-byte header. */
bool ipc_send(const uint8_t header[4], const void *data, uint32_t len);
/* Called for each message the CP sends, before its buffer goes back. */
typedef void (*ipc_receiver)(uint32_t endpoint, const volatile uint8_t *data, uint32_t len);
void ipc_set_receiver(ipc_receiver fn);
/* The CP's requests on CAPI2 answered where the vendor's kernel answers
 * them (cprpc.c), and the text of its log endpoint logged as lines. */
void cprpc_rx(const volatile uint8_t *data, uint32_t len);
/* Asks the CP for airplane mode on both SIMs: false if not sent. */
bool cprpc_send_norf(void);
void cplog_rx(const volatile uint8_t *data, uint32_t len);
void cplog_set_enabled(bool enabled);
void cprpc_status(say_fn say);
/* The crash summary at that physical address in the CP's RAM. */
void cp_crash_print(uint32_t addr, say_fn say);
/* The one the CP left in the IPC block, or that address if not 0. */
void ipc_crash_print(uint32_t addr, say_fn say);

/* A pad by its offset from PADCTRL_BASE. */
void pad_write(uint32_t off, uint32_t val);
uint32_t pad_read(uint32_t off);

void gpio_init(void);
/* From the tick: the watchdog's bark is a check there. */
void wdt_tick(void);
uint32_t gic_cpu_save(void);
void gic_cpu_restore(uint32_t ppis);
/* The distributor kept across full dormant. */
#define SOC_GIC_SAVE 1
void gic_save(void);
void gic_restore(void);
/* dormant.S: see there. */
uint32_t dormant_suspend(void);
void dormant_entry(void);
void secondary_park(void);
extern volatile uint32_t secondary_parked[16], secondary_ctl[16];
uint32_t sec_call(uint32_t service, uint32_t *exit_code);

/* The ids regulator_enable takes. */
enum bcmpmu_reg_id {
	PMU_REG_CAM1 = 1,
	PMU_REG_CAM2,
	PMU_REG_USB,
	PMU_REG_VIB,
	PMU_REG_GP1,
	PMU_REG_GP2,
	PMU_REG_GP3,
	PMU_REG_RF,
	PMU_REG_SIM1,
	PMU_REG_SIM2,
	PMU_REG_SD,
	PMU_REG_SDX,
	PMU_REG_MMC1,
	PMU_REG_MMC2,
	PMU_REG_AUD,
	PMU_REG_MIC,
	PMU_REG_LV1,
	PMU_REG_LV2,
	PMU_REG_IOSR2
};

bool bcmpmu_init(void);
/* map is 0 or 1; 0 on success. */
int bcmpmu_read(uint8_t map, uint8_t reg, uint8_t *val);
int bcmpmu_write(uint8_t map, uint8_t reg, uint8_t val);
int bcmpmu_update(uint8_t map, uint8_t reg, uint8_t mask, uint8_t val);
int bcmpmu_adc_read(uint8_t channel, uint16_t *raw);
void bcmpmu_shutdown(void);
void bcmpmu_power_off(void);
/* Reads and clears the interrupt status, passing the charger's to the
 * callback. */
void bcmpmu_poll_irqs(void);
bool bcmpmu_is_vbus_present(void);
#define SOC_PMU_GAUGE 1
/* `gauge [keep on|off | cal]`: whether the gauge counts in PMU state 0,
 * or a fast offset calibration. */
void bcmpmu_gauge_command(const char *args, say_fn say);
/* The OTG block off while USB rests, with `usb otg auto`. */
void bcmpmu_otg_rest(bool rest);
#define SOC_PMU_OTG 1
/* `usb otg [auto|on]`. */
void bcmpmu_otg_command(const char *args, say_fn say);
void bcmpmu_vbus_irq_init(void);
bool bcmpmu_take_vbus_irq(void) __attribute__((warn_unused_result));
void bcmpmu_set_charger_cb(void (*fn)(uint8_t int1, uint8_t int2, uint8_t int3, uint8_t int4));

/* u-boot left the panel showing its picture, set up as the display
 * driver would. */
bool bcm_boot_is_panel_lit(void);
/* What u-boot does after the next reset, an S1_REASON. */
void reboot_set_reason(uint32_t reason);
#endif
#endif
