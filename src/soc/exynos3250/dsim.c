/* The DSI master, polled. The order in dsim_start matters. */
#include "asteroid.h"
#include "dsim.h"
#include "dsim_pkt.h"

#define STATUS    (DSIM_BASE + 0x00)
#define SWRST     (DSIM_BASE + 0x04)
#define CLKCTRL   (DSIM_BASE + 0x08)
#define TIMEOUT   (DSIM_BASE + 0x0c)
#define CONFIG    (DSIM_BASE + 0x10)
#define ESCMODE   (DSIM_BASE + 0x14)
#define MDRESOL   (DSIM_BASE + 0x18)
#define INTSRC    (DSIM_BASE + 0x2c)
#define INTMSK    (DSIM_BASE + 0x30)
#define PKTHDR    (DSIM_BASE + 0x34)
#define PAYLOAD   (DSIM_BASE + 0x38)
#define RXFIFO    (DSIM_BASE + 0x3c)
#define FIFOCTRL  (DSIM_BASE + 0x44)
#define PLLCTRL   (DSIM_BASE + 0x4c)
#define PLLTMR    (DSIM_BASE + 0x50)
#define PHYACCHR  (DSIM_BASE + 0x54)
#define PHYACCHR1 (DSIM_BASE + 0x58)

#define STATUS_STOP_D0      BIT(0)
#define STATUS_STOP_CLK     BIT(8)
#define STATUS_HS_CLK_READY BIT(10)
#define STATUS_PLL_STABLE   BIT(31)
#define SWRST_RESET         BIT(0)
#define SWRST_FUNC          BIT(16)
#define CLK_ESC_DIV         0xffffu
#define CLK_LANE_ESC(x)     ((uint32_t)(x) << 19)
#define CLK_BYTE_EN         BIT(24)
#define CLK_BYTE_SRC        (3u << 25)
#define CLK_PLL_BYPASS      BIT(27)
#define CLK_ESC_EN          BIT(28)
#define CLK_HS_REQUEST      BIT(31)
#define CFG_LANES           0x3u /* clock and data 0 */
#define CFG_VIDEO           BIT(25)
#define CFG_BURST           (3u << 26)
#define CFG_VC              (3u << 18)
#define CFG_FORMAT          (7u << 12)
#define CFG_FORMAT_888      (7u << 12)
#define ESC_TX_LP           BIT(6)
#define ESC_CMD_LP          BIT(7)
#define ESC_STOP_COUNT      (0x7ffu << 21)
#define RESOL_STANDBY       BIT(31)
#define RESOL(w, h)         ((uint32_t)(h) << 16 | (w))
#define INT_SFR_FIFO_EMPTY  BIT(29)
#define INT_FRAME_DONE      BIT(24)
#define INT_RX_DONE         BIT(18)
#define FIFO_POINTERS       0x1fu
#define FIFO_HEADER_EMPTY   BIT(22)
#define PLL_S(s)            ((uint32_t)(s) << 1)
#define PLL_M(m)            ((uint32_t)(m) << 4)
#define PLL_P(p)            ((uint32_t)(p) << 13)
#define PLL_EN              BIT(23)
#define PLL_BAND(b)         ((uint32_t)(b) << 24)
#define AFC_CODE(c)         ((uint32_t)(c) << 5)
#define AFC_EN              BIT(14)

#define CMU_GATE_SCLK_LCD (CMU_BASE + 0xc834u)
#define CMU_GATE_IP_LCD   (CMU_BASE + 0xc934u)
#define GATE_DSIM0        BIT(3)
#define GATE_SCLK_MIPI0   BIT(3)
#define PMU_MIPI_PHY0     (PMU_BASE + 0x710u)
#define PHY_ENABLE        BIT(0)
#define PHY_SRESETN       BIT(1) /* the camera's side, sharing the enable */
#define PHY_MRESETN       BIT(2)
#define PMU_LCD0_STATUS   (PMU_BASE + 0x3c84u)
#define PD_ON             7u

#define WIDTH       320u
#define HEIGHT      320u
#define PLL_P_DIV   3u
#define PLL_M_MUL   125u
#define PLL_S_SHIFT 1u
#define PLL_BAND_N  8u /* for 450 to 510 MHz */
#define AFC         3u /* for 8 MHz into the PLL */
#define ESC_DIV     4u
#define PLL_LOCK    500u /* PLLTMR ticks */

#define SETTLE_MS     10u
#define PLL_US        10000u
#define STOP_US       10000u
#define LANE_IDLE_US  1000u
#define HEADER_US     2000u
#define TRANSFER_US   60000u
#define RX_FIFO_DEPTH 64u
#define BTA_TIMEOUT   0xffu
#define LPDR_TIMEOUT  0xffffu

static bool cmd_lp = true, high_speed;

static bool wait_set(uint32_t reg, uint32_t mask, uint32_t us)
{
	uint32_t t0 = time_us();
	while ((readl(reg) & mask) != mask)
		if (time_us() - t0 > us)
			return false;
	return true;
}

/* Registers of a block gated or powered down stall the bus. */
static bool live(void)
{
	return (readl(PMU_LCD0_STATUS) & PD_ON) == PD_ON && (readl(CMU_GATE_IP_LCD) & GATE_DSIM0);
}

static void mode(void)
{
	if (!live())
		return;
	uint32_t esc = readl(ESCMODE) & ~(ESC_TX_LP | ESC_CMD_LP);
	if (!high_speed)
		esc |= ESC_TX_LP | ESC_CMD_LP;
	else if (cmd_lp)
		esc |= ESC_CMD_LP;
	writel(esc, ESCMODE);
	uint32_t clk = readl(CLKCTRL) & ~CLK_HS_REQUEST;
	writel(high_speed ? clk | CLK_HS_REQUEST : clk, CLKCTRL);
}

void dsim_hs(bool on)
{
	high_speed = on;
	mode();
}

void dsim_cmd_lp(bool on)
{
	cmd_lp = on;
	mode();
}

static bool pll_on(void)
{
	writel((readl(PHYACCHR) & ~AFC_CODE(7)) | AFC_EN | AFC_CODE(AFC), PHYACCHR);
	writel(PLL_BAND(PLL_BAND_N) | PLL_P(PLL_P_DIV) | PLL_M(PLL_M_MUL) | PLL_S(PLL_S_SHIFT),
	       PLLCTRL);
	writel(PLL_LOCK, PLLTMR);
	writel(readl(CLKCTRL) & ~(CLK_PLL_BYPASS | CLK_BYTE_SRC), CLKCTRL);
	writel(readl(PLLCTRL) | PLL_EN, PLLCTRL);
	if (!wait_set(STATUS, STATUS_PLL_STABLE, PLL_US)) {
		log_printf("dsim: PLL not stable, %08lx\n", readl(PLLCTRL));
		return false;
	}
	uint32_t clk = readl(CLKCTRL) & ~(CLK_ESC_EN | CLK_ESC_DIV);
	writel(clk | CLK_BYTE_EN | CLK_ESC_EN | ESC_DIV | CLK_LANE_ESC(CFG_LANES), CLKCTRL);
	return true;
}

static void wait_ms(uint32_t ms)
{
	uint32_t t0 = time_ms();
	while (time_ms() - t0 < ms)
		wdt_feed();
}

bool dsim_start(void)
{
	writel(readl(PMU_MIPI_PHY0) | PHY_ENABLE | PHY_MRESETN, PMU_MIPI_PHY0);
	writel(readl(CMU_GATE_IP_LCD) | GATE_DSIM0, CMU_GATE_IP_LCD);
	writel(readl(CMU_GATE_SCLK_LCD) | GATE_SCLK_MIPI0, CMU_GATE_SCLK_LCD);
	wait_ms(SETTLE_MS);
	writel(SWRST_RESET, SWRST);
	writel(readl(SWRST) | SWRST_FUNC, SWRST);
	writel(readl(PHYACCHR1) & ~3u, PHYACCHR1);
	writel(readl(FIFOCTRL) & ~FIFO_POINTERS, FIFOCTRL);
	wait_ms(SETTLE_MS);
	writel(readl(FIFOCTRL) | FIFO_POINTERS, FIFOCTRL);
	writel(CFG_LANES, CONFIG);
	if (!pll_on())
		return false;
	uint32_t t0 = time_us();
	uint32_t st;
	while (!((st = readl(STATUS)) & STATUS_STOP_D0) ||
	       !(st & (STATUS_STOP_CLK | STATUS_HS_CLK_READY)))
		if (time_us() - t0 > STOP_US) {
			log_printf("dsim: lanes not in stop state, %08lx\n", st);
			return false;
		}
	writel(readl(ESCMODE) | ESC_STOP_COUNT, ESCMODE);
	writel(BTA_TIMEOUT << 16 | LPDR_TIMEOUT, TIMEOUT);
	wait_ms(SETTLE_MS);
	dsim_hs(false);
	writel(RESOL(WIDTH, HEIGHT), MDRESOL);
	uint32_t cfg = readl(CONFIG) & ~(CFG_VIDEO | CFG_BURST | CFG_VC | CFG_FORMAT);
	writel(cfg | CFG_BURST | CFG_FORMAT_888, CONFIG);
	writel(INT_SFR_FIFO_EMPTY | INT_RX_DONE | INT_FRAME_DONE, INTSRC);
	writel(~(INT_SFR_FIFO_EMPTY | INT_RX_DONE | INT_FRAME_DONE), INTMSK);
	writel(readl(MDRESOL) | RESOL_STANDBY, MDRESOL);
	return true;
}

void dsim_stop(void)
{
	if (live()) {
		writel(readl(MDRESOL) & ~RESOL_STANDBY, MDRESOL);
		dsim_hs(false);
		writel(readl(CLKCTRL) & ~(CLK_LANE_ESC(CFG_LANES) | CLK_ESC_EN | CLK_BYTE_EN),
		       CLKCTRL);
		writel(readl(PLLCTRL) & ~PLL_EN, PLLCTRL);
	}
	high_speed = false;
	writel(readl(CMU_GATE_IP_LCD) & ~GATE_DSIM0, CMU_GATE_IP_LCD);
	writel(readl(CMU_GATE_SCLK_LCD) & ~GATE_SCLK_MIPI0, CMU_GATE_SCLK_LCD);
	uint32_t phy = readl(PMU_MIPI_PHY0) & ~PHY_MRESETN;
	if (!(phy & PHY_SRESETN))
		phy &= ~PHY_ENABLE;
	writel(phy, PMU_MIPI_PHY0);
}

static void lane_idle(void)
{
	uint32_t t0 = time_us();
	while (!(readl(STATUS) & STATUS_STOP_D0) && time_us() - t0 < LANE_IDLE_US)
		;
}

void dsim_frame_begin(void)
{
	if (live())
		writel(INT_FRAME_DONE, INTSRC);
}

bool dsim_frame_sent(uint32_t timeout_us)
{
	if (!live() || !wait_set(INTSRC, INT_FRAME_DONE, timeout_us))
		return false;
	lane_idle();
	return true;
}

static int header(uint32_t h)
{
	if (!wait_set(FIFOCTRL, FIFO_HEADER_EMPTY, HEADER_US))
		return -1;
	writel(h, PKTHDR);
	return 0;
}

/* Only a packet with a payload sets the FIFO's empty interrupt. */
static bool sent(bool payload)
{
	return payload ? wait_set(INTSRC, INT_SFR_FIFO_EMPTY, TRANSFER_US) :
			 wait_set(FIFOCTRL, FIFO_HEADER_EMPTY, TRANSFER_US);
}

int dsim_write(const uint8_t *d, unsigned n)
{
	uint32_t h, words[DSIM_PAYLOAD_WORDS];
	int nw = dsim_dcs_packet(d, n, &h, words);
	if (nw < 0 || !live())
		return -1;
	lane_idle();
	writel(INT_SFR_FIFO_EMPTY, INTSRC);
	for (int i = 0; i < nw; i++)
		writel(words[i], PAYLOAD);
	if (header(h) || !sent(nw > 0)) {
		log_printf("dsim: command %02x not sent, status %08lx fifo %08lx\n", d[0],
			   readl(STATUS), readl(FIFOCTRL));
		return -1;
	}
	return 0;
}

static unsigned rx_drain(uint32_t *words, unsigned max)
{
	unsigned n = 0;
	for (unsigned i = 0; i < RX_FIFO_DEPTH; i++) {
		uint32_t w = readl(RXFIFO);
		if (w == DSIM_RX_FIFO_EMPTY)
			break;
		if (n < max)
			words[n++] = w;
	}
	return n;
}

int dsim_read(uint8_t cmd, uint8_t *buf, unsigned n)
{
	uint32_t words[1 + DSIM_PAYLOAD_WORDS];
	if (!n || n > DSIM_PAYLOAD_MAX || !live())
		return -1;
	bool was_lp = cmd_lp;
	dsim_cmd_lp(true);
	rx_drain(words, 0);
	lane_idle();
	writel(INT_RX_DONE, INTSRC);
	int ret = -1;
	if (!header(dsim_header(DSI_MAX_RETURN, (uint8_t)n, 0)) &&
	    !header(dsim_header(DSI_DCS_READ, cmd, 0)) &&
	    wait_set(INTSRC, INT_RX_DONE, TRANSFER_US))
		ret = dsim_rx_parse(words, rx_drain(words, ARRAY_SIZE(words)), buf, n);
	writel(INT_RX_DONE, INTSRC);
	dsim_cmd_lp(was_lp);
	return ret;
}
