/* The eMMC's DesignWare host, polled. A 32-bit FIFO access takes no entry. */
#include "asteroid.h"
#include "mshc_clk.h"
#include "storage/emmc_host.h"

#define CMU_SRC_FSYS       (CMU_BASE + 0xc240u)
#define CMU_DIV_FSYS1      (CMU_BASE + 0xc544u)
#define CMU_DIV_STAT_FSYS1 (CMU_BASE + 0xc644u)
#define CMU_GATE_SCLK_FSYS (CMU_BASE + 0xc840u)
#define GATE_SCLK_MMC0     BIT(0)
#define MMC0_SEL_MASK      0xfu
#define MMC0_SEL_MPLL_PRE  6u
#define MMC0_DIV_MASK      0xff0fu
#define MMC0_DIV_STAT      (BIT(0) | BIT(8))
#define SCLK_MAX_HZ        100000000u
#define SRC_MIN_HZ         200000000u
#define SRC_MAX_HZ         800000000u

#define CTRL    0x000u
#define PWREN   0x004u
#define CLKDIV  0x008u
#define CLKSRC  0x00cu
#define CLKENA  0x010u
#define TMOUT   0x014u
#define CTYPE   0x018u
#define BLKSIZ  0x01cu
#define BYTCNT  0x020u
#define INTMASK 0x024u
#define CMDARG  0x028u
#define CMD     0x02cu
#define RESP0   0x030u
#define RESP1   0x034u
#define RINTSTS 0x044u
#define STATUS  0x048u
#define FIFOTH  0x04cu
#define VERID   0x06cu
#define HCON    0x070u
#define UHS_REG 0x074u
#define BMOD    0x080u
#define CLKSEL  0x09cu
#define RDDQS   0x180u
#define DLINE   0x188u

#define CTRL_RESET      BIT(0)
#define CTRL_FIFO_RESET BIT(1)
#define CTRL_DMA_RESET  BIT(2)
#define CTRL_RESETS     (CTRL_RESET | CTRL_FIFO_RESET | CTRL_DMA_RESET)
#define BMOD_SWR        BIT(0)
#define CLKEN_ON        BIT(0)
#define CLKEN_LOW_PWR   BIT(16)
#define CTYPE_4BIT      BIT(0)
#define CTYPE_8BIT      BIT(16)
#define UHS_18V         BIT(0)
#define TMOUT_MAX       0xffffffffu
/* Half the FIFO each way, bursts of 8. */
#define FIFO_DEPTH 128u
#define FIFOTH_SET (2u << 28 | (FIFO_DEPTH / 2 - 1) << 16 | FIFO_DEPTH / 2)
/* Sample on phase 0, drive on phase 1, the controller's divider at 2. */
#define CLKSEL_SDR 0x01010000u
/* DDR200 off, its timers and delay line at their defaults. */
#define RDDQS_SET 0x00121400u
#define DLINE_SET 0x00020040u
#define CIU_DIV   2u
/* LDO11 and LDO12 follow it. */
#define EMMC_EN GPK0(2)

#define CMD_RESP_EXP   BIT(6)
#define CMD_RESP_LONG  BIT(7)
#define CMD_CHECK_CRC  BIT(8)
#define CMD_DATA_EXP   BIT(9)
#define CMD_WRITE      BIT(10)
#define CMD_SEND_STOP  BIT(12)
#define CMD_PRV_WAIT   BIT(13)
#define CMD_STOP_ABORT BIT(14)
#define CMD_SEND_INIT  BIT(15)
#define CMD_UPD_CLK    BIT(21)
#define CMD_USE_HOLD   BIT(29)
#define CMD_START      BIT(31)

#define INT_RE    BIT(1)
#define INT_CDONE BIT(2)
#define INT_DTO   BIT(3)
#define INT_TXDR  BIT(4)
#define INT_RXDR  BIT(5)
#define INT_RCRC  BIT(6)
#define INT_DCRC  BIT(7)
#define INT_RTO   BIT(8)
#define INT_DRTO  BIT(9)
#define INT_HTO   BIT(10)
#define INT_FRUN  BIT(11)
#define INT_HLE   BIT(12)
#define INT_SBE   BIT(13)
#define INT_ACD   BIT(14)
#define INT_EBE   BIT(15)
/* On writes the end bit error is the card's CRC answer. */
#define INT_DATA_ERRORS (INT_DCRC | INT_DRTO | INT_HTO | INT_FRUN | INT_HLE | INT_SBE)

#define STATUS_BUSY         BIT(9)
#define STATUS_FIFO(s)      ((s) >> 17 & 0x1fffu)
#define DATA                0x200u
#define STATUS_OUT_OF_RANGE BIT(31)
#define CIU_US              10000u
#define CMD_US              100000u
#define BUSY_US             1000000u

static uint32_t in_hz, clkdiv, ctype;

static inline uint32_t rd(uint32_t r)
{
	return readl(MSHC0_BASE + r);
}

static inline void wr(uint32_t v, uint32_t r)
{
	writel(v, MSHC0_BASE + r);
}

static void gates(bool on)
{
	uint32_t flags = irq_save();
	uint32_t ip = readl(CMU_GATE_IP_FSYS), sclk = readl(CMU_GATE_SCLK_FSYS);
	writel(on ? ip | GATE_SDMMC0 : ip & ~GATE_SDMMC0, CMU_GATE_IP_FSYS);
	writel(on ? sclk | GATE_SCLK_MMC0 : sclk & ~GATE_SCLK_MMC0, CMU_GATE_SCLK_FSYS);
	irq_restore(flags);
}

static bool wait_clear(uint32_t r, uint32_t mask, uint32_t us)
{
	uint32_t t0 = time_us();
	while (rd(r) & mask)
		if (time_us() - t0 > us)
			return false;
	return true;
}

/* Clock settings only reach the card side through a command of their own. */
static bool ciu_update(void)
{
	wr(CMD_START | CMD_UPD_CLK | CMD_PRV_WAIT, CMD);
	if (wait_clear(CMD, CMD_START, CIU_US))
		return true;
	log_printf("emmc: clock update not taken, rintsts %08lx status %08lx\n", rd(RINTSTS),
		   rd(STATUS));
	return false;
}

static bool clock_apply(void)
{
	wr(0, CLKENA);
	if (!ciu_update())
		return false;
	wr(clkdiv, CLKDIV);
	wr(0, CLKSRC);
	if (!ciu_update())
		return false;
	wr(CLKEN_ON | CLKEN_LOW_PWR, CLKENA);
	return ciu_update();
}

/* A rate MPLL cannot give counts as its fastest, so the card is at worst too slow. */
static uint32_t sclk_setup(void)
{
	static bool said;
	uint32_t src = cmu_mpll_pre_hz(), got;
	if (src < SRC_MIN_HZ || src > SRC_MAX_HZ) {
		if (!said)
			log_printf("emmc: div_mpll_pre reads %lu Hz, divided as %lu Hz\n", src,
				   (uint32_t)SRC_MAX_HZ);
		said = true;
		src = SRC_MAX_HZ;
	}
	uint32_t pre = mshc_pre_ratio(src, SCLK_MAX_HZ, &got);
	uint32_t flags = irq_save();
	writel((readl(CMU_SRC_FSYS) & ~MMC0_SEL_MASK) | MMC0_SEL_MPLL_PRE, CMU_SRC_FSYS);
	writel((readl(CMU_DIV_FSYS1) & ~MMC0_DIV_MASK) | pre << 8, CMU_DIV_FSYS1);
	irq_restore(flags);
	uint32_t t0 = time_us();
	while (readl(CMU_DIV_STAT_FSYS1) & MMC0_DIV_STAT)
		if (time_us() - t0 > 1000) {
			log_printf("emmc: sclk divider still changing, stat %08lx\n",
				   readl(CMU_DIV_STAT_FSYS1));
			break;
		}
	return got;
}

static bool reset(uint32_t bits)
{
	wr(bits, CTRL);
	return wait_clear(CTRL, bits, CIU_US);
}

static bool core_setup(void)
{
	if (!reset(CTRL_RESETS))
		return false;
	wr(0, CLKENA);
	ciu_update();
	in_hz = sclk_setup() / CIU_DIV;
	wr(0, CTRL);
	wr(BMOD_SWR, BMOD);
	wr(0, BMOD);
	wr(1, PWREN);
	wr(0, INTMASK);
	wr(~0u, RINTSTS);
	wr(TMOUT_MAX, TMOUT);
	wr(FIFOTH_SET, FIFOTH);
	wr(ctype, CTYPE);
	wr(UHS_18V, UHS_REG);
	wr(CLKSEL_SDR, CLKSEL);
	wr(RDDQS_SET, RDDQS);
	wr(DLINE_SET, DLINE);
	return true;
}

static const uint8_t bus_pins[] = {
	GPK0(0), GPK0(1), GPK0(3), GPK0(4), GPK0(5), GPK0(6), GPL0(0), GPL0(1), GPL0(2), GPL0(3),
};

/* u-boot leaves pull-ups on the data lines and none on the strobe, gpk0-7. */
static void pads_setup(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(bus_pins); i++)
		gpio_config(bus_pins[i], 2, 0, GPIO_PULL_NONE, 8);
	gpio_config(GPK0(7), 2, 0, GPIO_PULL_DOWN, 2);
}

int emmc_host_init(struct emmc_info *card)
{
	gates(true);
	card->mci_version = rd(VERID) & 0xffff;
	card->caps = rd(HCON);
	card->power_control = true;
	ctype = 0;
	pads_setup();
	bool ok = core_setup();
	clkdiv = mshc_clkdiv(in_hz, 400000, &card->clock_hz);
	ok = ok && clock_apply();
	static bool said;
	if (!said || !ok)
		log_printf("emmc: DesignWare host %04lx hcon %08lx, input %lu Hz, %s\n",
			   card->mci_version, card->caps, in_hz, ok ? "ready" : "did not reset");
	said = true;
	if (!ok)
		return -1;
	delay_ms(1);
	return 0;
}

int emmc_host_clock(uint32_t hz, uint32_t *actual)
{
	if (rd(STATUS) & STATUS_BUSY)
		return -1;
	clkdiv = mshc_clkdiv(in_hz, hz, actual);
	return clock_apply() ? 0 : -2;
}

/* A busy card is programming, which a reset of the controller does not stop. */
static void recover(bool data)
{
	bool ok = reset(CTRL_FIFO_RESET | CTRL_DMA_RESET);
	wr(~0u, RINTSTS);
	if (data) {
		wr(0, CMDARG);
		wr(CMD_START | CMD_USE_HOLD | CMD_STOP_ABORT | CMD_RESP_EXP | CMD_CHECK_CRC | 12,
		   CMD);
		uint32_t t0 = time_us();
		while (!(rd(RINTSTS) & INT_CDONE))
			if (time_us() - t0 > CMD_US) {
				ok = false;
				break;
			}
		wait_clear(STATUS, STATUS_BUSY, BUSY_US);
		ok = reset(CTRL_FIFO_RESET) && ok;
		wr(~0u, RINTSTS);
	}
	if (ok)
		return;
	log_printf("emmc: resetting the controller, status %08lx\n", rd(STATUS));
	reset(CTRL_RESETS);
	wr(~0u, RINTSTS);
	clock_apply();
}

static int fail(const struct emmc_cmd *c, const char *what, uint32_t st, bool data, int r)
{
	log_printf("emmc: cmd%lu arg %08lx %s: rintsts %08lx status %08lx\n", c->index, c->arg,
		   what, st, rd(STATUS));
	recover(data);
	return r;
}

static int transfer(struct emmc_cmd *c)
{
	uint64_t *p = (uint64_t *)(void *)emmc_bounce;
	volatile uint64_t *fifo = (volatile uint64_t *)(MSHC0_BASE + DATA);
	uint32_t left = c->blocks * c->blksz / sizeof *p;
	uint32_t errors = INT_DATA_ERRORS | (c->read ? 0 : INT_EBE);
	uint32_t done = INT_DTO | (c->blocks > 1 ? INT_ACD : 0);
	uint32_t limit = c->timeout_us ? c->timeout_us : BUSY_US, t0 = time_us(), st;
	for (;;) {
		st = rd(RINTSTS);
		if (st & errors)
			return fail(c, "transfer error", st, true, -4);
		uint32_t n = STATUS_FIFO(rd(STATUS));
		n = c->read ? n : FIFO_DEPTH - n;
		n = n < left ? n : left;
		if (n) {
			left -= n;
			if (c->read)
				while (n--)
					*p++ = *fifo;
			else
				while (n--)
					*fifo = *p++;
			wr(INT_RXDR | INT_TXDR, RINTSTS);
			t0 = time_us();
			continue;
		}
		if (!left && (st & done) == done)
			break;
		if (time_us() - t0 > limit)
			return fail(c, "transfer timeout", st, true, -5);
		wdt_feed();
	}
	wr(~0u, RINTSTS);
	if (c->blocks == 1)
		return 0;
	/* A read that ends at the last sector may be told it went past it. */
	uint32_t stop = rd(RESP1) & STATUS_ERRORS & (c->read ? ~STATUS_OUT_OF_RANGE : ~0u);
	if (stop)
		log_printf("emmc: cmd%lu arg %08lx: stop status %08lx\n", c->index, c->arg, stop);
	return stop ? -6 : 0;
}

int emmc_host_send(struct emmc_cmd *c)
{
	if (c->blocks && (c->blksz & 7 || c->blocks * c->blksz > sizeof emmc_bounce))
		return -1;
	uint32_t type = c->flags & 3;
	bool abort = c->index == 0;
	if (!abort && c->index != 13 && !wait_clear(STATUS, STATUS_BUSY, BUSY_US)) {
		log_printf("emmc: cmd%lu: card busy, status %08lx\n", c->index, rd(STATUS));
		recover(false);
		return -1;
	}
	wr(~0u, RINTSTS);
	uint32_t cmd = CMD_START | CMD_USE_HOLD | c->index;
	if (type != CMD_RESP_NONE)
		cmd |= CMD_RESP_EXP;
	if (type == CMD_RESP_136)
		cmd |= CMD_RESP_LONG;
	if (c->flags & CMD_CRC)
		cmd |= CMD_CHECK_CRC;
	if (c->index == 0)
		cmd |= CMD_SEND_INIT;
	if (abort)
		cmd |= CMD_STOP_ABORT;
	if (c->blocks) {
		wr(c->blksz, BLKSIZ);
		wr(c->blocks * c->blksz, BYTCNT);
		reset(CTRL_FIFO_RESET);
		cmd |= CMD_DATA_EXP | CMD_PRV_WAIT | (c->read ? 0 : CMD_WRITE) |
		       (c->blocks > 1 ? CMD_SEND_STOP : 0);
	}
	wr(c->arg, CMDARG);
	dsb();
	wr(cmd, CMD);
	if (!wait_clear(CMD, CMD_START, CIU_US))
		return fail(c, "not taken", rd(RINTSTS), false, -1);
	uint32_t st, t0 = time_us();
	while (!((st = rd(RINTSTS)) & (INT_CDONE | INT_HLE)))
		if (time_us() - t0 > CMD_US)
			return fail(c, "no response", st, false, -1);
	if (st & INT_RTO)
		return fail(c, "response timeout", st, false, -1);
	if (st & (INT_RE | INT_HLE) || ((c->flags & CMD_CRC) && (st & INT_RCRC)))
		return fail(c, "response error", st, false, -2);
	wr(INT_CDONE, RINTSTS);
	if (type == CMD_RESP_136)
		for (unsigned i = 0; i < 4; i++)
			c->resp[i] = rd(RESP0 + 4 * i);
	else
		c->resp[0] = rd(RESP0);
	if (c->blocks)
		return transfer(c);
	if (type == CMD_RESP_48_BUSY &&
	    !wait_clear(STATUS, STATUS_BUSY, c->timeout_us ? c->timeout_us : BUSY_US))
		return fail(c, "busy timeout", st, false, -3);
	return 0;
}

void emmc_host_open_drain(bool on)
{
}

void emmc_host_high_speed(void)
{
}

unsigned emmc_host_max_width(void)
{
	return 8;
}

void emmc_host_set_width(unsigned bits)
{
	ctype = bits == 8 ? CTYPE_8BIT : bits == 4 ? CTYPE_4BIT : 0;
	wr(ctype, CTYPE);
}

/* A system sleep can leave the settings in place and a read running. */
int emmc_host_rest(bool on)
{
	if (on) {
		wr(0, CLKENA);
		ciu_update();
		gates(false);
		return 0;
	}
	gates(true);
	return core_setup() && clock_apply() ? 0 : -10;
}

/* The pins are inputs before the enable drops, so they do not feed the card. */
void emmc_host_power(bool on)
{
	if (on) {
		gpio_set(EMMC_EN, 1);
		gpio_config(EMMC_EN, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		delay_ms(10);
		return;
	}
	gates(true);
	emmc_host_rest(true);
	for (unsigned i = 0; i < ARRAY_SIZE(bus_pins); i++)
		gpio_config(bus_pins[i], 0, GPIO_INPUT,
			    bus_pins[i] == GPK0(0) ? GPIO_PULL_DOWN : GPIO_PULL_NONE, 2);
	gpio_config(GPK0(7), 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_set(EMMC_EN, 0);
	gpio_config(EMMC_EN, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
}
