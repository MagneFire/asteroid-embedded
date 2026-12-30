/* rinato's S6E63J0X03 AMOLED in command mode, behind FIMD and the DSI master. */
#include <string.h>
#include "asteroid.h"
#include "soc/mmu.h"
#include "display.h"
#include "s6e63j0x03.h"
#include "soc/exynos3250/dsim.h"

#define WIDTH       320
#define HEIGHT      320
#define FRAME_BYTES (WIDTH * HEIGHT * 4)

#define VIDCON0      (FIMD_BASE + 0x000)
#define WINCON0      (FIMD_BASE + 0x020)
#define SHADOWCON    (FIMD_BASE + 0x034)
#define VIDOSD0A     (FIMD_BASE + 0x040)
#define VIDOSD0B     (FIMD_BASE + 0x044)
#define VIDOSD0C     (FIMD_BASE + 0x048)
#define VIDW00ADD0B0 (FIMD_BASE + 0x0a0)
#define VIDW00ADD1B0 (FIMD_BASE + 0x0d0)
#define VIDW00ADD2   (FIMD_BASE + 0x100)
#define VIDINTCON0   (FIMD_BASE + 0x130)
#define VIDINTCON1   (FIMD_BASE + 0x134)
#define VIDOUT_CON   (FIMD_BASE + 0x20000)
#define VIDCON1      (FIMD_BASE + 0x20004)
#define VIDTCON2     (FIMD_BASE + 0x20018)
#define TRIGCON      (FIMD_BASE + 0x201a4)
#define I80IFCONFA0  (FIMD_BASE + 0x201b0)
#define I80IFCONFB0  (FIMD_BASE + 0x201b8)

#define VIDCON0_ENVID     (BIT(1) | BIT(0))
#define VIDCON0_DSI_EN    BIT(30)
#define VIDCON0_I80_LDI0  (2u << 26)
#define VIDCON0_CLKVALUP  BIT(16)
#define VIDCON0_CLKVAL(n) ((uint32_t)(n) << 6)
#define VIDCON0_VCLKFREE  BIT(5)
#define VIDCON0_CLKDIR    BIT(4)
#define VIDCON1_INV_VCLK  BIT(7)
#define WINCON_ENWIN      BIT(0)
#define WINCON_BPP_888    0xbu
#define WINCON_WSWP       BIT(15)
#define SHADOWCON_C0      BIT(0)
#define SHADOWCON_PROTECT BIT(10)
#define OSD_RIGHT(v)      (((v) >> 11) & 0x7ffu)
#define OSD_BOTTOM(v)     ((v) & 0x7ffu)
#define OSD_XY(x, y)      ((uint32_t)(x) << 11 | (y))
#define TCON2(w, h)       ((uint32_t)((h) - 1) << 11 | ((w) - 1))
#define ADD2_PAGEWIDTH(v) ((v) & 0x1fffu)
#define ADD2_OFFSET(v)    (((v) >> 13) & 0x1fffu)
#define INT_ENABLE        BIT(0)
#define INT_I80IFDONE     BIT(17)
#define INT_SYSSUBCON     BIT(18)
#define INT_SYSMAINCON    BIT(19)
#define INT_I80_PENDING   BIT(2)
#define TRGMODE_ENABLE    BIT(0)
#define SWTRGCMD          BIT(1)
#define VIDOUT_I80_LDI0   (2u << 8)
#define VIDOUT_BIT0       BIT(0)
#define I80_WR_ACTIVE(n)  ((uint32_t)(n) << 8)
#define I80IFEN           BIT(0)

#define SYSREG_LCDBLK_CFG  0x10010210u
#define LCDBLK_FIMD_BYPASS BIT(1)
#define LCDBLK_VT_MASK     (3u << 10)
#define LCDBLK_VT_I80      (1u << 10)

#define CMU_SRC_LCD       (CMU_BASE + 0xc234u)
#define CMU_SRC_MASK_LCD  (CMU_BASE + 0xc334u)
#define CMU_DIV_LCD       (CMU_BASE + 0xc534u)
#define CMU_GATE_SCLK_LCD (CMU_BASE + 0xc834u)
#define CMU_GATE_IP_LCD   (CMU_BASE + 0xc934u)
#define GATE_FIMD0        BIT(0)
#define GATE_DSIM0        BIT(3)
#define SRC_FIMD0         0xfu
#define SRC_MIPI0         (0xfu << 12)
#define SRC_FIMD0_LCD_BLK 0xcu
#define SRC_FIMD0_XUSBXTI 0x1u
#define SRC_MIPI0_XUSBXTI (1u << 12)
#define DIV_FIMD0         0xfu
#define DIV_FIMD_MIPI     (DIV_FIMD0 | 0xffu << 16)
#define DIV_FIMD_MAX      16u
#define MPLL_LCD_BLK_DIV  11u
#define SCLK_FIMD_MAX_HZ  50000000u
#define PMU_LCD0_CONFIG   (PMU_BASE + 0x3c80u)
#define PMU_LCD0_STATUS   (PMU_BASE + 0x3c84u)
#define PMU_LCD0_OPTION   (PMU_BASE + 0x3c88u)
#define PMU_LCD0_CLKSTOP  (PMU_BASE + 0x1150u)
#define PMU_LCD0_RESET    (PMU_BASE + 0x1170u)
#define LCD0_OPTION_STOCK 2u
#define PD_ON             7u
#define PD_US             10000u
/* Two clocks a pixel at twice 60 frames a second, so a frame is out well before the next TE. */
#define VCLK_HZ (WIDTH * HEIGHT * 2u * 2u * 60u)

#define RESET_PIN GPE0(1)
#define TE_PIN    GPX0(6)
#define ESD_PIN   GPX1(7)
#define LDO_MIPI  6
#define LDO_VCI   16
#define LDO_VDD3  20
#define MIPI_UV   1000000u
#define VCI_UV    3300000u
#define VDD3_UV   1800000u

#define DCS_SLEEP_IN     0x10
#define DCS_SLEEP_OUT    0x11
#define DCS_PARTIAL      0x12
#define DCS_NORMAL       0x13
#define DCS_DISPLAY_OFF  0x28
#define DCS_DISPLAY_ON   0x29
#define DCS_PARTIAL_AREA 0x30
#define DCS_TEAR_ON      0x35
#define DCS_IDLE_OFF     0x38
#define DCS_IDLE_ON      0x39
#define DCS_BRIGHTNESS   0x51
#define DCS_CONTROL      0x53
#define MCS_MTP_KEY      0xf1
#define MCS_ID           0xd3
#define ID_LEN           6
#define CMD_MAX          48

#define POWER_ON_MS   25
#define RESET_LOW_MS  1
#define RESET_HIGH_MS 6
#define SLEEP_MS      120
#define POWER_OFF_MS  130

#define TE_TIMEOUT_US      100000u
#define EDGE_TIMEOUT_US    20000u
#define FRAME_TIMEOUT_US   50000u
#define FRAME_OUT_US       5000u
#define MISSES_MAX         3u
#define RESTART_GAP_MS     1000u
#define RESTART_GAP_MAX_MS 64000u
#define STABLE_MS          10000u

/* clang-format off */
static const struct dcs_step init[] = {
	{ 0xf0, 2, 0, { 0x5a, 0x5a } },
	{ MCS_MTP_KEY, 2, 0, { 0x5a, 0x5a } },
	{ 0xf2, 2, 0, { 0x1c, 0x28 } },
	{ 0xb5, 3, 0, { 0x00, 0x01, 0x00 } },
	{ 0x2a, 4, 0, { 0x00, 0x14, 0x01, 0x53 } },
	{ 0x2b, 4, 0, { 0x00, 0x00, 0x01, 0x3f } },
	{ 0xf8, 13, 0, { 0x08, 0x08, 0x08, 0x17, 0x00, 0x2a, 0x02, 0x26, 0x00, 0x00, 0x02, 0x00,
			 0x00 } },
	{ 0xf7, 1, 0, { 0x02 } },
	{ DCS_SLEEP_OUT, 0, SLEEP_MS, { 0 } },
	{ DCS_BRIGHTNESS, 1, 0, { 0xff } },
	{ DCS_CONTROL, 1, 0, { 0x20 } },
	{ 0x55, 1, 0, { 0x00 } },
	{ 0xb1, 2, 0, { 0x00, 0x09 } },
	{ 0x36, 1, 0, { 0x40 } },
	{ DCS_TEAR_ON, 1, 0, { 0x00 } },
	{ MCS_MTP_KEY, 2, 0, { 0xa5, 0xa5 } },
};
static const struct dcs_step idle_on[] = {
	{ DCS_PARTIAL_AREA, 2, 0, { 0x00, 0x00 } },
	{ DCS_PARTIAL, 0, 0, { 0 } },
	{ DCS_IDLE_ON, 0, 0, { 0 } },
};
static const struct dcs_step idle_off[] = {
	{ DCS_IDLE_OFF, 0, 0, { 0 } },
	{ DCS_NORMAL, 0, 0, { 0 } },
};
static const struct dcs_step sleep_in[] = {
	{ DCS_DISPLAY_OFF, 0, 0, { 0 } },
	{ DCS_SLEEP_IN, 0, 0, { 0 } },
};
/* clang-format on */

static struct {
	uint32_t wincon0, osd_a, osd_b, osd_c, add2;
} kept = {
	WINCON_BPP_888 << 2 | WINCON_WSWP | WINCON_ENWIN,
	0,
	OSD_XY(WIDTH - 1, HEIGHT - 1),
	WIDTH * HEIGHT,
	WIDTH * 4,
};

static uint32_t vclk_bits, sclk_hz, vclk_hz;

struct fb fb;
bool display_panel_kept;
static bool started, powered, panel_asleep = true, idle, resting, link, supplied, esd_on, fresh;
static bool parked, updating;
static volatile bool kicked, armed, edge_due, esd, pushed;
static unsigned misses, te_misses;
static volatile uint32_t te_edges;
static uint32_t frames, waits, timeouts, kicked_t, armed_t, park_timeouts;
static uint32_t restart_t, restart_gap, shown_t;
static uint8_t level = 255, rev, white = 0xff;
static const uint8_t *gamma_sent;
static void (*idle_hook)(void);

void display_set_idle_hook(void (*fn)(void))
{
	idle_hook = fn;
}

uint32_t display_get_timeouts(void)
{
	return timeouts;
}

uint32_t display_get_frames(void)
{
	return frames;
}

uint32_t display_get_waits(void)
{
	return waits;
}

uint32_t *display_get_backbuffer(void)
{
	return fb.buf[fb.back];
}

void display_splash_size(uint32_t *w, uint32_t *h)
{
	*w = *h = started ? WIDTH : 0;
}

static int command(uint8_t cmd, const uint8_t *p, unsigned n)
{
	uint8_t d[1 + CMD_MAX];
	if (n > CMD_MAX)
		return -EINVAL;
	d[0] = cmd;
	if (n)
		memcpy(d + 1, p, n);
	return dsim_write(d, 1 + n);
}

static int run(const struct dcs_step *s, unsigned n)
{
	int ret = 0;
	for (unsigned i = 0; i < n; i++) {
		ret |= command(s[i].cmd, s[i].data, s[i].len);
		if (s[i].delay_ms)
			delay_ms_fed(s[i].delay_ms);
	}
	return ret;
}

static int mtp_key(bool on)
{
	const uint8_t k[2] = { on ? 0x5a : 0xa5, on ? 0x5a : 0xa5 };
	return command(MCS_MTP_KEY, k, 2);
}

static bool brightness_sent(void)
{
	return s6e63j0x03_get_gamma(level) == gamma_sent &&
	       s6e63j0x03_get_white(level, rev) == white;
}

static int brightness_apply(void)
{
	int ret = 0;
	uint8_t w = s6e63j0x03_get_white(level, rev);
	if (w != white) {
		ret |= command(DCS_BRIGHTNESS, &w, 1);
		ret |= command(DCS_CONTROL, (const uint8_t[]){ 0x20 }, 1);
		white = w;
	}
	const uint8_t *gamma = s6e63j0x03_get_gamma(level);
	ret |= mtp_key(true);
	ret |= dsim_write(gamma, S6E63J0X03_GAMMA_LEN);
	ret |= mtp_key(false);
	gamma_sent = ret ? NULL : gamma;
	return ret;
}

static bool done(void)
{
	return readl(VIDINTCON1) & INT_I80_PENDING;
}

static void trigger(void)
{
	writel(INT_I80_PENDING, VIDINTCON1);
	dsim_frame_begin();
	pushed = true;
	writel(readl(TRIGCON) | TRGMODE_ENABLE | SWTRGCMD, TRIGCON);
	armed = false;
	kicked = true;
	kicked_t = time_us();
	frames++;
}

static void te_wait(bool on)
{
	if (on)
		gpio_irq_ack(TE_PIN);
	gpio_irq_set_enabled(TE_PIN, on);
}

static void te_irq(unsigned n)
{
	te_edges++;
	edge_due = false;
	te_wait(false);
	if (!armed)
		return;
	trigger();
	te_misses = 0;
}

static void esd_irq(unsigned n)
{
	esd = true;
}

static void esd_watch(bool on)
{
	if (on) {
		gpio_config(ESD_PIN, 0, GPIO_INPUT, GPIO_PULL_DOWN, 0);
		gpio_irq_config(ESD_PIN, GPIO_IRQ_EDGE_FALLING, esd_irq);
		gpio_irq_ack(ESD_PIN);
		esd = false;
	}
	gpio_irq_set_enabled(ESD_PIN, on);
	esd_on = on;
	if (!on)
		gpio_config(ESD_PIN, 0, GPIO_INPUT, GPIO_PULL_DOWN, 0);
}

static void te_missed(void)
{
	timeouts++;
	if (++te_misses == MISSES_MAX)
		log_printf("display: no tearing signal for %u frames, %lu edges so far\n",
			   MISSES_MAX, te_edges);
}

static void nap(void)
{
	uint32_t flags = irq_save();
	if (!in_irq() && timer_get_left_ms() <= 1 && (armed || edge_due || (kicked && !done())))
		wfi();
	irq_restore(flags);
}

static void frame_wait(void)
{
	if (!armed && !kicked)
		return;
	uint32_t t0 = time_us();
	while (armed) {
		if (idle_hook && !in_irq())
			idle_hook();
		if (time_us() - armed_t > TE_TIMEOUT_US) {
			uint32_t f = irq_save();
			if (armed) {
				te_wait(false);
				trigger();
				te_missed();
			}
			irq_restore(f);
		}
		nap();
	}
	bool sent;
	while (!(sent = done())) {
		if (idle_hook && !in_irq())
			idle_hook();
		if (!kicked)
			return;
		if (time_us() - kicked_t > FRAME_TIMEOUT_US)
			break;
		nap();
	}
	waits += time_us() - t0;
	kicked = false;
	writel(INT_I80_PENDING, VIDINTCON1);
	if (sent) {
		misses = 0;
		if (!te_misses && !esd && esd_on && time_ms() - shown_t >= STABLE_MS)
			restart_gap = 0;
		return;
	}
	timeouts++;
	if (++misses == MISSES_MAX)
		log_printf("display: no transfer done flag after %u frames (vidintcon %08lx %08lx, "
			   "trigcon %08lx)\n",
			   MISSES_MAX, readl(VIDINTCON0), readl(VIDINTCON1), readl(TRIGCON));
}

static void edge_wait(void)
{
	if (!esd_on || te_misses)
		return;
	uint32_t start = time_us();
	edge_due = true;
	te_wait(true);
	while (edge_due && time_us() - start <= EDGE_TIMEOUT_US) {
		if (idle_hook && !in_irq())
			idle_hook();
		nap();
	}
	te_wait(false);
	edge_due = false;
}

static void push(const uint32_t *buf)
{
	uint32_t at = (uint32_t)(uintptr_t)buf;
	frame_wait();
	writel(readl(SHADOWCON) | SHADOWCON_PROTECT, SHADOWCON);
	writel(at, VIDW00ADD0B0);
	writel(at + FRAME_BYTES, VIDW00ADD1B0);
	writel(readl(SHADOWCON) & ~SHADOWCON_PROTECT, SHADOWCON);
	fresh = false;
	static uint32_t edges_seen;
	if (te_misses >= MISSES_MAX && te_edges != edges_seen)
		te_misses = 0;
	edges_seen = te_edges;
	uint32_t f = irq_save();
	if (te_misses < MISSES_MAX) {
		armed = true;
		armed_t = time_us();
	} else {
		trigger();
	}
	te_wait(true);
	irq_restore(f);
}

static bool window_ok(void)
{
	uint32_t wincon = readl(WINCON0), osd_b = readl(VIDOSD0B), add2 = readl(VIDW00ADD2);
	if ((readl(VIDCON0) & VIDCON0_ENVID) != VIDCON0_ENVID || !(wincon & WINCON_ENWIN)) {
		log_printf("display: FIMD or window 0 off\n");
		return false;
	}
	if (OSD_RIGHT(osd_b) + 1 != WIDTH || OSD_BOTTOM(osd_b) + 1 != HEIGHT ||
	    ADD2_PAGEWIDTH(add2) != WIDTH * 4 || ADD2_OFFSET(add2)) {
		log_printf("display: window 0 is %lux%lu, %lu bytes a line\n", OSD_RIGHT(osd_b) + 1,
			   OSD_BOTTOM(osd_b) + 1, ADD2_PAGEWIDTH(add2));
		return false;
	}
	return true;
}

static void fimd_keep(void)
{
	kept.wincon0 = readl(WINCON0);
	kept.osd_a = readl(VIDOSD0A);
	kept.osd_b = readl(VIDOSD0B);
	kept.osd_c = readl(VIDOSD0C);
	kept.add2 = readl(VIDW00ADD2);
}

/* The done flag is polled, but only set with its interrupt enabled. */
static void fimd_int_setup(void)
{
	writel(INT_I80_PENDING, VIDINTCON1);
	writel((readl(VIDINTCON0) & ~INT_SYSSUBCON) | INT_ENABLE | INT_I80IFDONE | INT_SYSMAINCON,
	       VIDINTCON0);
}

static void fimd_start(void)
{
	writel((readl(SYSREG_LCDBLK_CFG) & ~LCDBLK_VT_MASK) | LCDBLK_FIMD_BYPASS | LCDBLK_VT_I80,
	       SYSREG_LCDBLK_CFG);
	writel(I80_WR_ACTIVE(1) | I80IFEN, I80IFCONFA0);
	writel(0, I80IFCONFB0);
	writel(VIDOUT_I80_LDI0 | VIDOUT_BIT0, VIDOUT_CON);
	writel(VIDCON1_INV_VCLK, VIDCON1);
	writel(TCON2(WIDTH, HEIGHT), VIDTCON2);
	writel(TRGMODE_ENABLE, TRIGCON);
	writel(kept.wincon0 & ~WINCON_ENWIN, WINCON0);
	writel(kept.osd_a, VIDOSD0A);
	writel(kept.osd_b, VIDOSD0B);
	writel(kept.osd_c, VIDOSD0C);
	writel(kept.add2, VIDW00ADD2);
	uint32_t at = (uint32_t)(uintptr_t)fb.buf[fb.back ^ 1];
	writel(at, VIDW00ADD0B0);
	writel(at + FRAME_BYTES, VIDW00ADD1B0);
	writel(SHADOWCON_C0, SHADOWCON);
	fimd_int_setup();
	writel(VIDCON0_DSI_EN | VIDCON0_I80_LDI0 | VIDCON0_CLKVALUP | VIDCON0_VCLKFREE | vclk_bits |
		       VIDCON0_ENVID,
	       VIDCON0);
	writel(kept.wincon0 | WINCON_ENWIN, WINCON0);
}

static bool lcd0_power(bool on)
{
	uint32_t want = on ? PD_ON : 0;
	writel(LCD0_OPTION_STOCK, PMU_LCD0_OPTION);
	writel(0, PMU_LCD0_CLKSTOP);
	writel(0, PMU_LCD0_RESET);
	writel(want, PMU_LCD0_CONFIG);
	if (reg_wait(PMU_LCD0_STATUS, PD_ON, want, PD_US))
		return true;
	log_printf("display: lcd0 domain stays %lx\n", readl(PMU_LCD0_STATUS) & PD_ON);
	return false;
}

static void clocks(bool on)
{
	if (!on) {
		writel(readl(CMU_GATE_IP_LCD) & ~GATE_FIMD0, CMU_GATE_IP_LCD);
		writel(readl(CMU_GATE_SCLK_LCD) & ~GATE_FIMD0, CMU_GATE_SCLK_LCD);
		return;
	}
	uint32_t src = SRC_FIMD0_LCD_BLK | SRC_MIPI0_XUSBXTI, d = 1;
	sclk_hz = cmu_read_mpll_hz() / MPLL_LCD_BLK_DIV;
	if (sclk_hz < VCLK_HZ) {
		src = SRC_FIMD0_XUSBXTI | SRC_MIPI0_XUSBXTI;
		sclk_hz = XUSBXTI_HZ;
	} else {
		d = (sclk_hz + SCLK_FIMD_MAX_HZ - 1) / SCLK_FIMD_MAX_HZ;
		d = d > DIV_FIMD_MAX ? DIV_FIMD_MAX : d;
		sclk_hz /= d;
	}
	uint32_t clkval = (sclk_hz + VCLK_HZ - 1) / VCLK_HZ;
	vclk_bits = clkval > 1 ? VIDCON0_CLKDIR | VIDCON0_CLKVAL(clkval - 1) : 0;
	vclk_hz = sclk_hz / clkval;
	/* The slowest divider while the source changes, so FIMD never runs above its rate. */
	writel(readl(CMU_DIV_LCD) | DIV_FIMD0, CMU_DIV_LCD);
	writel((readl(CMU_SRC_LCD) & ~(SRC_FIMD0 | SRC_MIPI0)) | src, CMU_SRC_LCD);
	writel(readl(CMU_SRC_MASK_LCD) | BIT(0) | BIT(12), CMU_SRC_MASK_LCD);
	writel((readl(CMU_DIV_LCD) & ~DIV_FIMD_MIPI) | (d - 1), CMU_DIV_LCD);
	writel(readl(CMU_GATE_IP_LCD) | GATE_FIMD0, CMU_GATE_IP_LCD);
	writel(readl(CMU_GATE_SCLK_LCD) | GATE_FIMD0, CMU_GATE_SCLK_LCD);
}

static bool lcd0_on(void)
{
	return (readl(PMU_LCD0_STATUS) & PD_ON) == PD_ON;
}

static bool link_up(void)
{
	if (regulator_enable(LDO_MIPI, MIPI_UV)) {
		log_printf("display: ldo %u not on\n", LDO_MIPI);
		return false;
	}
	if (!lcd0_power(true))
		return false;
	clocks(true);
	fimd_start();
	link = dsim_start();
	if (link)
		dsim_cmd_lp(true);
	return link;
}

static void link_down(void)
{
	if (lcd0_on() && (readl(CMU_GATE_IP_LCD) & GATE_FIMD0))
		writel(readl(VIDCON0) & ~VIDCON0_ENVID, VIDCON0);
	dsim_stop();
	clocks(false);
	link = false;
	lcd0_power(false);
}

static void supplies_off(void)
{
	gpio_set(RESET_PIN, 0);
	delay_ms_fed(RESET_LOW_MS + RESET_HIGH_MS);
	regulator_disable(LDO_VCI);
	regulator_disable(LDO_VDD3);
	supplied = false;
}

static bool supplies_on(void)
{
	gpio_set(RESET_PIN, 0);
	gpio_config(RESET_PIN, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 0);
	supplied = !regulator_enable(LDO_VDD3, VDD3_UV) && !regulator_enable(LDO_VCI, VCI_UV);
	if (!supplied) {
		log_printf("display: panel supplies not on\n");
		return false;
	}
	delay_ms_fed(POWER_ON_MS);
	for (unsigned i = 0; i < 2; i++) {
		gpio_set(RESET_PIN, 0);
		delay_ms_fed(RESET_LOW_MS);
		gpio_set(RESET_PIN, 1);
		delay_ms_fed(RESET_HIGH_MS);
	}
	return true;
}

/* Grouped per gamma point, three colours each, V255 two bytes a colour. */
static void hex_points(const uint8_t *b, char *s)
{
	static const char digit[] = "0123456789abcdef";
	for (unsigned i = 0; i < S6E63J0X03_MTP_LEN; i++) {
		if (i && (i < 21 ? i % 3 == 0 : i % 2 == 1))
			*s++ = ' ';
		*s++ = digit[b[i] >> 4];
		*s++ = digit[b[i] & 0xf];
	}
	*s = 0;
}

static void gamma_calibrate(void)
{
	static bool done;
	uint8_t mtp[S6E63J0X03_MTP_LEN];
	char hex[3 * S6E63J0X03_MTP_LEN];
	if (done)
		return;
	switch (s6e63j0x03_load(mtp_key, dsim_read, mtp)) {
	case S6E63J0X03_CAL_OK:
		hex_points(s6e63j0x03_get_gamma(255) + 1, hex);
		log_printf("display: gamma from calibration, 300 cd %s\n", hex);
		break;
	case S6E63J0X03_CAL_BAD:
		hex_points(mtp, hex);
		log_printf("display: gamma fixed, calibration implausible: %s\n", hex);
		break;
	case S6E63J0X03_CAL_NO_KEY:
		log_printf("display: gamma fixed for now, calibration key not taken\n");
		return;
	case S6E63J0X03_CAL_NO_READ:
		log_printf("display: gamma fixed for now, calibration not read\n");
		return;
	case S6E63J0X03_CAL_UNSTABLE:
		log_printf("display: gamma fixed for now, calibration reads differ\n");
		return;
	}
	done = true;
}

static void panel_id(void)
{
	static bool read;
	uint8_t id[ID_LEN];
	if (read)
		return;
	mtp_key(true);
	int n = dsim_read(MCS_ID, id, ID_LEN);
	mtp_key(false);
	if (n != ID_LEN) {
		log_printf("display: panel ID not read (%d)\n", n);
		return;
	}
	read = true;
	rev = id[5];
	log_printf("display: panel %02x %02x %02x %02x %02x %02x, version %u.%u.%u\n", id[0], id[1],
		   id[2], id[3], id[4], id[5], id[3], id[2], id[5]);
}

static bool panel_start(void)
{
	if (!supplies_on())
		return false;
	white = 0xff;
	gamma_sent = NULL;
	idle = false;
	if (run(init, ARRAY_SIZE(init))) {
		log_printf("display: panel does not take its settings\n");
		return false;
	}
	panel_id();
	gamma_calibrate();
	brightness_apply();
	return true;
}

static void panel_off(void)
{
	if (link && supplied) {
		run(sleep_in, ARRAY_SIZE(sleep_in));
		delay_ms_fed(POWER_OFF_MS);
	}
	supplies_off();
}

static bool start(void)
{
	if (!link_up() || !panel_start()) {
		log_printf("display: not started\n");
		panel_off();
		link_down();
		return false;
	}
	dsim_hs(true);
	powered = true;
	resting = false;
	fresh = true;
	te_misses = 0;
	misses = 0;
	return true;
}

static void stop(void)
{
	frame_wait();
	esd_watch(false);
	dsim_hs(false);
	panel_off();
	link_down();
	powered = false;
	resting = false;
	parked = updating = false;
}

static void park(void)
{
	if (parked || !powered || panel_asleep || !idle || !link)
		return;
	if (pushed && !dsim_frame_sent(FRAME_OUT_US))
		log_printf("display: frame not out before parking\n");
	if (updating && timeouts != park_timeouts)
		log_printf("display: update before parking had %lu timeouts\n",
			   timeouts - park_timeouts);
	pushed = updating = false;
	te_wait(false);
	esd_watch(false);
	link_down();
	parked = resting = true;
}

/* Only the link: the panel is still in idle mode with its picture, so no reset or settings. */
static void unpark(void)
{
	if (!parked)
		return;
	parked = false;
	updating = true;
	park_timeouts = timeouts;
	if (!link_up()) {
		log_printf("display: link not up after parking\n");
		stop();
		return;
	}
	dsim_hs(true);
	resting = false;
	/* Like stock, nothing while parked counts as ESD; one held back by the restart gap stays. */
	if (!esd)
		esd_watch(true);
}

static void show(void)
{
	if (fresh) {
		push(fb.buf[fb.back ^ 1]);
		frame_wait();
	}
	command(DCS_DISPLAY_ON, NULL, 0);
	esd_watch(true);
	shown_t = time_ms();
}

static void recover(void)
{
	uint32_t now = time_ms();
	if (restart_gap && now - restart_t < restart_gap)
		return;
	restart_t = now;
	restart_gap = restart_gap ? restart_gap * 2 : RESTART_GAP_MS;
	if (restart_gap > RESTART_GAP_MAX_MS)
		restart_gap = RESTART_GAP_MAX_MS;
	if (powered) {
		log_printf("display: %s, starting it again\n",
			   esd ? "ESD event" : "tearing signal gone");
		stop();
	}
	bool was_idle = idle;
	esd = false;
	if (!start()) {
		idle = was_idle;
		return;
	}
	if (was_idle) {
		run(idle_on, ARRAY_SIZE(idle_on));
		idle = true;
	}
	if (!panel_asleep)
		show();
}

bool display_init(void)
{
	fb.width = fb.stride = WIDTH;
	fb.height = fb.panel_height = HEIGHT;
	fb.buf[0] = (uint32_t *)(uintptr_t)FB_BASE;
	fb.buf[1] = (uint32_t *)(uintptr_t)(FB_BASE + FRAME_BYTES);
	gpio_config(TE_PIN, 0, GPIO_INPUT, GPIO_PULL_NONE, 0);
	gpio_irq_config(TE_PIN, GPIO_IRQ_EDGE_RISING, te_irq);
	esd_watch(false);
	uint32_t gate = readl(CMU_GATE_IP_LCD), pd = readl(PMU_LCD0_STATUS);
	bool live = (gate & GATE_FIMD0) && (pd & PD_ON) == PD_ON;
	if (!live)
		log_printf("display: FIMD clock %s, lcd0 domain %lx\n",
			   gate & GATE_FIMD0 ? "on" : "off", pd & PD_ON);
	live = live && window_ok();
	if (live) {
		fimd_keep();
		link_down();
	}
	started = true;
	memset(fb.buf[0], 0, FRAME_BYTES * 2);
	dcache_clean_range(fb.buf[0], FRAME_BYTES * 2);
	panel_asleep = false;
	/* The first frame tries again. */
	if (!start())
		return true;
	push(fb.buf[fb.back]);
	frame_wait();
	show();
	log_printf("display: %ux%u, started from off, FIMD %lu kHz, VCLK %lu kHz\n", WIDTH, HEIGHT,
		   sclk_hz / 1000, vclk_hz / 1000);
	return true;
}

bool display_rest(void)
{
	frame_wait();
	park();
	if (powered && !resting && idle) {
		dsim_hs(false);
		resting = true;
	}
	return true;
}

void display_active(void)
{
	unpark();
	if (!resting || !powered)
		return;
	dsim_hs(true);
	resting = false;
}

static void flip(bool touched)
{
	if (!started || panel_asleep)
		return;
	unpark();
	/* The tearing signal may not run in idle mode or with the display off. */
	if (!powered || esd || (te_misses >= MISSES_MAX && esd_on && !idle))
		recover();
	if (!powered)
		return;
	display_active();
	uint32_t *buf = fb.buf[fb.back];
	if (touched)
		dcache_clean_range(buf, FRAME_BYTES);
	push(buf);
	fb.back ^= 1;
}

void display_flip(void)
{
	flip(true);
}

void display_flip_untouched(void)
{
	flip(false);
}

void display_wait_idle(void)
{
	frame_wait();
}

bool display_take_lost(void)
{
	return false;
}

void display_lend(void)
{
}

void display_reclaim(void)
{
}

void display_start_lent(void)
{
}

bool display_is_showing(void)
{
	return powered && !panel_asleep;
}

uint8_t display_get_brightness(void)
{
	return level;
}

void display_set_brightness(uint8_t l)
{
	level = l;
	if (!powered || panel_asleep || idle || brightness_sent())
		return;
	display_active();
	frame_wait();
	edge_wait();
	brightness_apply();
}

void display_set_backlight_code(uint8_t code)
{
}

void display_set_idle(bool enabled)
{
	if (panel_asleep || enabled == idle)
		return;
	if (!powered) {
		idle = enabled;
		return;
	}
	display_active();
	frame_wait();
	if (enabled) {
		run(idle_on, ARRAY_SIZE(idle_on));
		idle = true;
		return;
	}
	run(idle_off, ARRAY_SIZE(idle_off));
	idle = false;
	updating = false;
	te_misses = 0;
	gamma_sent = NULL;
	brightness_apply();
}

void display_sleep(void)
{
	if (!started || panel_asleep)
		return;
	panel_asleep = true;
	if (!powered) {
		idle = false;
		return;
	}
	display_active();
	frame_wait();
	if (idle)
		run(idle_off, ARRAY_SIZE(idle_off));
	idle = false;
	stop();
}

void display_wake_hidden(void)
{
	if (!started || !panel_asleep)
		return;
	panel_asleep = false;
	start();
}

void display_show(void)
{
	if (!powered || panel_asleep)
		return;
	display_active();
	if (!powered)
		return;
	frame_wait();
	show();
}

void display_wake(void)
{
	display_wake_hidden();
	display_show();
}

int dsi_dcs_write(uint8_t cmd, const uint8_t *params, unsigned n)
{
	if (!powered)
		return -ENODEV;
	display_active();
	frame_wait();
	return command(cmd, params, n);
}

void dsi_low_power(bool on)
{
	if (powered)
		dsim_cmd_lp(on);
}
