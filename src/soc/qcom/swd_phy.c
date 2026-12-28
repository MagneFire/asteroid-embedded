/* Each bit is written straight to the pins' TLMM in/out words. The half
 * period is a busy loop, its count calibrated against the timer at each
 * open, with the CPU on its fast clock: asleep it runs on the crystal,
 * where a bit takes many times longer. At the top rates the register
 * writes alone take a half period. Waits feed the watchdog and run USB
 * at least every 20 ms. */
#include "asteroid.h"
#include "usb/usb.h"
#include "swd_phy.h"

#define CFG_OE     BIT(9)
#define SERVICE_MS 20u
#define CAL_LOOPS  200000u
#define DRIVE_MA   2u

static unsigned clk, dio;
static uint32_t clk_io, dio_io, dio_out, dio_in, half, khz = SWD_PHY_KHZ, loops_per_ms, serviced;

static void spin(uint32_t n)
{
	for (volatile uint32_t i = 0; i < n; i++)
		;
}

static void calibrate(void)
{
	uint32_t t0 = time_us();
	spin(CAL_LOOPS);
	uint32_t us = time_us() - t0;
	loops_per_ms = (uint32_t)((uint64_t)CAL_LOOPS * 1000 / (us ? us : 1));
}

uint32_t swd_phy_set_khz(uint32_t want)
{
	if (want < SWD_PHY_KHZ_MIN)
		want = SWD_PHY_KHZ_MIN;
	if (want > SWD_PHY_KHZ_MAX)
		want = SWD_PHY_KHZ_MAX;
	if (cpu_clock_is_slow())
		cpu_clock_set_mode(CPU_CLOCK_FAST);
	if (!loops_per_ms)
		calibrate();
	khz = want;
	half = loops_per_ms / (2 * khz);
	return khz;
}

uint32_t swd_phy_get_khz(void)
{
	return khz;
}

static void out(void *ctx, uint32_t bits, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		writel(bits >> i & 1 ? BIT(1) : 0, dio_io);
		spin(half);
		writel(BIT(1), clk_io);
		spin(half);
		writel(0, clk_io);
	}
}

static uint32_t in(void *ctx, unsigned n)
{
	uint32_t v = 0;
	for (unsigned i = 0; i < n; i++) {
		spin(half);
		v |= (readl(dio_io) & 1) << i;
		writel(BIT(1), clk_io);
		spin(half);
		writel(0, clk_io);
	}
	return v;
}

static void drive(void *ctx, bool on)
{
	writel(on ? dio_out : dio_in, TLMM_GPIO_CFG(dio));
}

static uint32_t now_us(void *ctx)
{
	return time_us();
}

static void service(void)
{
	uint32_t now = time_ms();
	if (now - serviced < SERVICE_MS)
		return;
	serviced = now;
	wdt_feed();
	usb_poll();
}

static void sleep_us(void *ctx, uint32_t us)
{
	service();
	delay_us(us);
}

static const struct swd_pins pins = { .out = out,
				      .in = in,
				      .drive = drive,
				      .now_us = now_us,
				      .sleep_us = sleep_us };

const struct swd_pins *swd_phy_open(unsigned swclk, unsigned swdio)
{
	clk = swclk;
	dio = swdio;
	clk_io = TLMM_GPIO_IO(clk);
	dio_io = TLMM_GPIO_IO(dio);
	writel(0, clk_io);
	gpio_config(clk, 0, 1, GPIO_PULL_NONE, DRIVE_MA);
	writel(BIT(1), dio_io);
	gpio_config(dio, 0, 1, GPIO_PULL_UP, DRIVE_MA);
	dio_out = gpio_read_raw_config(dio);
	dio_in = dio_out & ~CFG_OE;
	loops_per_ms = 0;
	swd_phy_set_khz(khz);
	serviced = time_ms();
	return &pins;
}

void swd_phy_close(void)
{
	writel(0, clk_io);
	writel(dio_in, TLMM_GPIO_CFG(dio));
}
