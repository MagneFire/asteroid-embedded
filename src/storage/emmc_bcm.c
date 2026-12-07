/* The eMMC's host on the BCM23550, SDIO2: an SDHCI 3.0 core behind
 * Broadcom's wrapper at 0x8000, eight data lines, the card's supplies
 * always on and the pads muxed by u-boot. The KPM clock manager feeds
 * it 52 MHz from ref_52m, which the SDHCI divider brings down to the
 * card clock. The wrapper's registers need a millisecond between
 * writes, gates the core's AHB clock and stands in for the card detect
 * pin, which has to read present or the core refuses commands. Every
 * access is 32 bits wide, as u-boot's are. Data moves through the
 * buffer register a block at a time. */
#include "asteroid.h"
#include "emmc_host.h"

#define KPM_POLICY0_MASK  0x010u
#define POLICY_SDIO2      BIT(5)
#define KPM_SDIO2_CLKGATE 0x35cu
#define KPM_SDIO2_DIV     0xa2cu
#define KPM_DIV_TRIG      0xafcu
#define KPM_AHB_SOFTRST   0x008u
#define GATE_AHB_EN       BIT(0)
#define GATE_AHB_SW       BIT(1)
#define GATE_CLK_EN       BIT(2)
#define GATE_CLK_SW       BIT(3)
#define GATE_SLEEP_EN     BIT(4)
#define GATE_AHB_RUN      BIT(16)
#define GATE_CLK_RUN      BIT(18)
#define GATE_SLEEP_RUN    BIT(20)
#define DIV_MASK          0x3fff7u
#define DIV_REF_52M       2u
#define TRIG_SDIO2        BIT(10)
#define RST_SDIO2         BIT(7)
#define BASE_HZ           52000000u

#define HC_BLK      0x004u
#define HC_ARG      0x008u
#define HC_CMD      0x00cu
#define HC_RESP     0x010u
#define HC_BUFFER   0x020u
#define HC_PRESENT  0x024u
#define HC_CTRL     0x028u
#define HC_CLK      0x02cu
#define HC_INT      0x030u
#define HC_INT_EN   0x034u
#define HC_INT_SIG  0x038u
#define HC_CTRL2    0x03cu
#define HC_CAPS     0x040u
#define HC_VERSION  0x0fcu
#define CORECTRL    0x8000u
#define CORESTAT    0x8004u
#define COREIMR     0x8008u
#define CORE_EN     BIT(0)
#define CORE_RESET  BIT(1)
#define CORE_CD_SW  BIT(0)
#define CORE_GAP_US 1000u

#define PRESENT_CMD   BIT(0)
#define PRESENT_DAT   BIT(1)
#define PRESENT_CARD  BIT(16)
#define CTRL_4BIT     BIT(1)
#define CTRL_HISPD    BIT(2)
#define CTRL_8BIT     BIT(5)
#define PWR_ON        BIT(8)
#define CLK_INT_EN    BIT(0)
#define CLK_STABLE    BIT(1)
#define CLK_SD_EN     BIT(2)
#define CLK_MASK      0xffffu
#define TIMEOUT_MAX   (0xeu << 16)
#define RESET_ALL     BIT(24)
#define RESET_CMD_DAT (BIT(25) | BIT(26))
#define INT_CMD_DONE  BIT(0)
#define INT_XFER_DONE BIT(1)
#define INT_WRITE_RDY BIT(4)
#define INT_READ_RDY  BIT(5)
#define INT_ERROR     BIT(15)
#define INT_SHOWN     0x03ff0033u
#define CAPS_3V3      BIT(24)
#define CAPS_3V0      BIT(25)
#define XFER_BLKCNT   BIT(1)
#define XFER_ACMD12   BIT(2)
#define XFER_READ     BIT(4)
#define XFER_MULTI    BIT(5)

static uint32_t clk_reg, ctrl_bits;
static uint8_t power_bits, spec;

static inline uint32_t hc_rl(uint32_t r)
{
	return readl(SDIO2_BASE + r);
}

static inline void hc_wl(uint32_t v, uint32_t r)
{
	writel(v, SDIO2_BASE + r);
}

static bool wait_for(uint32_t r, uint32_t mask, uint32_t want, uint32_t us)
{
	uint32_t t0 = time_us();
	while ((hc_rl(r) & mask) != want)
		if (time_us() - t0 > us)
			return false;
	return true;
}

static bool gate_wait(uint32_t mask, uint32_t want)
{
	uint32_t t0 = time_us();
	while ((readl(KPM_CCU_BASE + KPM_SDIO2_CLKGATE) & mask) != want)
		if (time_us() - t0 > 1000)
			return false;
	return true;
}

/* The bus and AHB clocks on or off under software control; the 32 kHz
 * one stays on, as the vendor's kernel keeps it across a rest. */
static bool clocks_on(bool on)
{
	uint32_t a = KPM_CCU_BASE + KPM_SDIO2_CLKGATE;
	ccu_unlock(KPM_CCU_BASE);
	uint32_t v = readl(a) | GATE_AHB_SW | GATE_CLK_SW;
	v = on ? v | GATE_AHB_EN | GATE_CLK_EN | GATE_SLEEP_EN : v & ~(GATE_AHB_EN | GATE_CLK_EN);
	writel(v, a);
	bool ok = gate_wait(GATE_AHB_RUN | GATE_CLK_RUN, on ? GATE_AHB_RUN | GATE_CLK_RUN : 0);
	ccu_lock(KPM_CCU_BASE);
	return ok;
}

/* The rate only takes with the clock running. */
static bool kpm_setup(void)
{
	if (!ccu_policy_mask(KPM_CCU_BASE, KPM_POLICY0_MASK, POLICY_SDIO2, true))
		return false;
	rst_assert(KPM_RST_BASE, KPM_AHB_SOFTRST, RST_SDIO2, false);
	if (!clocks_on(true) || !gate_wait(GATE_SLEEP_RUN, GATE_SLEEP_RUN))
		return false;
	ccu_unlock(KPM_CCU_BASE);
	uint32_t a = KPM_CCU_BASE + KPM_SDIO2_DIV;
	writel((readl(a) & ~DIV_MASK) | DIV_REF_52M, a);
	ccu_div_trigger(KPM_CCU_BASE, KPM_DIV_TRIG, TRIG_SDIO2);
	ccu_lock(KPM_CCU_BASE);
	return true;
}

static void hc_reset(uint32_t bits)
{
	hc_wl(hc_rl(HC_CLK) | bits, HC_CLK);
	wait_for(HC_CLK, bits, 0, 100000);
}

static void core_write(uint32_t v, uint32_t r)
{
	hc_wl(v, r);
	delay_us(CORE_GAP_US);
}

static bool core_setup(void)
{
	core_write(CORE_EN, CORECTRL);
	hc_wl(hc_rl(HC_CLK) & ~CLK_SD_EN, HC_CLK);
	delay_us(10);
	core_write(CORE_EN | CORE_RESET, CORECTRL);
	core_write(CORE_EN, CORECTRL);
	core_write(hc_rl(CORESTAT) | CORE_CD_SW, CORESTAT);
	hc_reset(RESET_ALL);
	core_write(0, COREIMR);
	if (!(hc_rl(HC_PRESENT) & PRESENT_CARD))
		core_write(hc_rl(CORESTAT) | CORE_CD_SW, CORESTAT);
	if (!power_bits) {
		uint32_t caps = hc_rl(HC_CAPS);
		uint8_t vol = (caps & CAPS_3V3) ? 7 : (caps & CAPS_3V0) ? 6 : 5;
		power_bits = (uint8_t)(vol << 1);
	}
	hc_wl((uint32_t)power_bits << 8, HC_CTRL);
	hc_wl((uint32_t)power_bits << 8 | PWR_ON | ctrl_bits, HC_CTRL);
	hc_wl(0, HC_CTRL2);
	hc_wl(INT_SHOWN, HC_INT_EN);
	hc_wl(0, HC_INT_SIG);
	hc_wl(~0u, HC_INT);
	return hc_rl(HC_PRESENT) & PRESENT_CARD;
}

static int clock_set(void)
{
	hc_wl(hc_rl(HC_CLK) & ~CLK_MASK, HC_CLK);
	hc_wl((hc_rl(HC_CLK) & ~CLK_MASK) | clk_reg, HC_CLK);
	if (!wait_for(HC_CLK, CLK_STABLE, CLK_STABLE, 20000))
		return -2;
	hc_wl(hc_rl(HC_CLK) | CLK_SD_EN, HC_CLK);
	return 0;
}

/* Base / 2N, 10 bits of N on SDHCI 3.0, a power of two to 128 before. */
int emmc_host_clock(uint32_t hz, uint32_t *actual)
{
	if (hc_rl(HC_PRESENT) & (PRESENT_CMD | PRESENT_DAT))
		return -1;
	uint32_t n = hz >= BASE_HZ ? 0 : (BASE_HZ + 2 * hz - 1) / (2 * hz);
	if (spec >= 2) {
		if (n > 1023)
			n = 1023;
	} else if (n) {
		uint32_t p = 1;
		while (p < n && p < 128)
			p <<= 1;
		n = p;
	}
	clk_reg = (n & 0xff) << 8 | (n >> 8 & 3) << 6 | CLK_INT_EN;
	*actual = n ? BASE_HZ / (2 * n) : BASE_HZ;
	return clock_set();
}

int emmc_host_init(struct emmc_info *card)
{
	if (!kpm_setup()) {
		log_printf("emmc: sdio2 clocks did not start, gate %08lx\n",
			   readl(KPM_CCU_BASE + KPM_SDIO2_CLKGATE));
		return -1;
	}
	ctrl_bits = 0;
	power_bits = 0;
	bool present = core_setup();
	uint32_t caps = hc_rl(HC_CAPS);
	card->caps = caps;
	card->mci_version = hc_rl(HC_VERSION) >> 16;
	spec = (uint8_t)card->mci_version;
	log_printf("emmc: sdhci version %04lx caps %08lx, bus power %u, card %s\n",
		   card->mci_version, caps, (unsigned)(power_bits >> 1),
		   present ? "present" : "missing");
	if (!present)
		return -1;
	if (emmc_host_clock(400000, &card->clock_hz))
		return -2;
	delay_ms(1);
	return 0;
}

static int fail(const struct emmc_cmd *c, const char *what, uint32_t st)
{
	log_printf("emmc: cmd%lu arg %08lx %s: int %08lx present %08lx\n", c->index, c->arg, what,
		   st, hc_rl(HC_PRESENT));
	hc_wl(~0u, HC_INT);
	hc_reset(RESET_CMD_DAT);
	return -(int)(st >> 16 ? st >> 16 : 0x10000);
}

int emmc_host_send(struct emmc_cmd *c)
{
	if (c->blocks && (c->blksz & 3 || c->blocks * c->blksz > sizeof emmc_bounce))
		return -1;
	uint32_t flags = c->flags, mode = 0;
	uint32_t busy = PRESENT_CMD |
			(c->blocks || (flags & 3) == CMD_RESP_48_BUSY ? PRESENT_DAT : 0);
	if (!wait_for(HC_PRESENT, busy, 0, 100000)) {
		log_printf("emmc: cmd%lu: lines busy %08lx\n", c->index, hc_rl(HC_PRESENT));
		hc_reset(RESET_CMD_DAT);
		return -1;
	}
	hc_wl(~0u, HC_INT);
	hc_wl((hc_rl(HC_CLK) & ~(0xfu << 16)) | TIMEOUT_MAX, HC_CLK);
	if (c->blocks) {
		hc_wl(c->blocks << 16 | c->blksz, HC_BLK);
		mode = c->read ? XFER_READ : 0;
		if (c->blocks > 1)
			mode |= XFER_MULTI | XFER_BLKCNT | XFER_ACMD12;
		flags |= CMD_DATA;
	}
	hc_wl(c->arg, HC_ARG);
	dsb();
	hc_wl((c->index << 8 | flags) << 16 | mode, HC_CMD);
	uint32_t st, t0 = time_us();
	while (!((st = hc_rl(HC_INT)) & (INT_CMD_DONE | INT_ERROR)))
		if (time_us() - t0 > 100000)
			return fail(c, "no response", st);
	if (st & INT_ERROR)
		return fail(c, "error", st);
	hc_wl(INT_CMD_DONE, HC_INT);
	if ((flags & 3) == CMD_RESP_136) {
		uint32_t r[4];
		for (unsigned i = 0; i < 4; i++)
			r[i] = hc_rl(HC_RESP + 4 * i);
		for (unsigned i = 0; i < 4; i++)
			c->resp[i] = r[i] << 8 | (i ? r[i - 1] >> 24 : 0);
	} else {
		c->resp[0] = hc_rl(HC_RESP);
	}
	if (!c->blocks && (flags & 3) != CMD_RESP_48_BUSY)
		return 0;
	uint32_t limit = c->timeout_us ? c->timeout_us : 1000000, block = 0, words = c->blksz / 4;
	uint32_t ready = c->read ? INT_READ_RDY : INT_WRITE_RDY;
	uint32_t *p = (uint32_t *)(void *)emmc_bounce;
	t0 = time_us();
	for (;;) {
		st = hc_rl(HC_INT);
		if (st & INT_ERROR)
			return fail(c, "transfer error", st);
		if (block < c->blocks && (st & ready)) {
			hc_wl(ready, HC_INT);
			for (uint32_t i = 0; i < words; i++) {
				if (c->read)
					*p++ = hc_rl(HC_BUFFER);
				else
					hc_wl(*p++, HC_BUFFER);
			}
			block++;
			continue;
		}
		if (block == c->blocks && (st & INT_XFER_DONE))
			break;
		if (time_us() - t0 > limit)
			return fail(c, "transfer timeout", st);
		wdt_feed();
	}
	hc_wl(INT_XFER_DONE, HC_INT);
	return 0;
}

void emmc_host_open_drain(bool on)
{
}

void emmc_host_high_speed(void)
{
	ctrl_bits |= CTRL_HISPD;
	hc_wl(hc_rl(HC_CTRL) | CTRL_HISPD, HC_CTRL);
}

unsigned emmc_host_max_width(void)
{
	return 8;
}

void emmc_host_set_width(unsigned bits)
{
	ctrl_bits &= ~(CTRL_8BIT | CTRL_4BIT);
	ctrl_bits |= bits == 8 ? CTRL_8BIT : bits == 4 ? CTRL_4BIT : 0;
	hc_wl((hc_rl(HC_CTRL) & ~(CTRL_8BIT | CTRL_4BIT)) | ctrl_bits, HC_CTRL);
}

/* A deep sleep that powers the block down takes the core's settings:
 * bus power off says so, and they are set again from what was chosen. */
int emmc_host_rest(bool on)
{
	if (on) {
		hc_wl(hc_rl(HC_CLK) & ~CLK_SD_EN, HC_CLK);
		clocks_on(false);
		pll1_8phase(PLL1_8PH_EMMC, false);
		return 0;
	}
	pll1_8phase(PLL1_8PH_EMMC, true);
	if (!clocks_on(true))
		return -10;
	if (!(hc_rl(HC_CTRL) & PWR_ON) && !core_setup())
		return -10;
	return clock_set() ? -10 : 0;
}
