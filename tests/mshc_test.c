#include <stdio.h>
#include <string.h>

static _Alignas(8) unsigned char regs[0x1000];
static unsigned char cmu[0x10000];

#include "check.h"
#undef MSHC0_BASE
#define MSHC0_BASE ((uintptr_t)regs)
#include "soc/exynos3250/mshc.c"

uint8_t emmc_bounce[EMMC_XFER_BLOCKS * EMMC_BLOCK] __attribute__((aligned(64)));

static uint32_t now, stop_status, card_status = 0x900;
static unsigned resets, fifo_resets, pads, inputs, refused;
static int emmc_en = -1;
/* A read someone else left running: nothing is taken until a reset. */
static bool stuck;
static bool busy;

uint32_t time_us(void)
{
	return now += 10;
}

uint32_t cmu_mpll_pre_hz(void)
{
	return 400000000u;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	if (n == GPK0(2)) {
		CHECK(!func && dir == GPIO_OUTPUT && emmc_en >= 0);
		return;
	}
	bool down = n == GPK0(7) || (!func && n == GPK0(0));
	CHECK(pull == (down ? GPIO_PULL_DOWN : GPIO_PULL_NONE));
	if (func) {
		CHECK(func == 2);
		pads++;
	} else {
		CHECK(dir == GPIO_INPUT && emmc_en == 1);
		inputs++;
	}
}

void gpio_set(unsigned pin, unsigned value)
{
	CHECK(pin == GPK0(2));
	emmc_en = (int)value;
}

void dsb(void)
{
}

uint32_t irq_save(void)
{
	return 0;
}

void irq_restore(uint32_t flags)
{
}

static uint32_t *reg(uint32_t a)
{
	uint32_t off = a - (uint32_t)(uintptr_t)regs;
	return (uint32_t *)(void *)(off < sizeof regs ? regs + off : cmu + (a & 0xfffc));
}

#define REG(r) (*reg((uint32_t)MSHC0_BASE + (r)))

uint32_t readl(uint32_t a)
{
	if (reg(a) == &REG(STATUS))
		return (busy ? STATUS_BUSY : 0) | (FIFO_DEPTH / 2) << 17;
	return *reg(a);
}

void writel(uint32_t v, uint32_t a)
{
	uint32_t *p = reg(a);
	if (p == &REG(CTRL)) {
		resets += v & CTRL_RESET ? 1 : 0;
		fifo_resets += v & CTRL_FIFO_RESET ? 1 : 0;
		if (v & CTRL_RESET) {
			stuck = false;
			REG(CMD) &= ~CMD_START;
		}
		v = 0;
	} else if (p == &REG(RINTSTS)) {
		v = *p & ~v;
	} else if (p == &REG(CMD) && stuck) {
		refused++;
		REG(RINTSTS) |= *p & CMD_START ? INT_HLE : INT_RXDR;
	} else if (p == &REG(CMD)) {
		if (!(v & CMD_UPD_CLK)) {
			REG(RINTSTS) |= INT_CDONE | (v & CMD_DATA_EXP ? INT_DTO : 0) |
					(v & CMD_SEND_STOP ? INT_ACD : 0);
			REG(RESP0) = card_status;
			REG(RESP1) = stop_status;
		}
		v &= ~CMD_START;
	}
	*p = v;
}

static int send(uint32_t index, uint32_t blocks, bool read)
{
	struct emmc_cmd c = {
		.index = index, .flags = R1, .blocks = blocks, .blksz = EMMC_BLOCK, .read = read
	};
	return emmc_host_send(&c);
}

int main(void)
{
	struct emmc_info card = { 0 };
	REG(VERID) = 0x260a;
	stuck = true;
	CHECK(!emmc_host_init(&card) && card.mci_version == 0x260a && pads == 11 && !refused);

	REG(CLKSEL) = REG(PWREN) = 0;
	CHECK(!emmc_host_rest(true) && !emmc_host_rest(false) && REG(CLKSEL) == CLKSEL_SDR);

	emmc_host_set_width(8);
	uint32_t div = REG(CLKDIV);
	CHECK(!emmc_host_rest(true));
	stuck = true;
	refused = 0;
	REG(CTYPE) = REG(CLKSEL) = REG(UHS_REG) = REG(TMOUT) = REG(FIFOTH) = 0;
	REG(INTMASK) = ~0u;
	CHECK(!emmc_host_rest(false) && !refused);
	CHECK(REG(CTYPE) == CTYPE_8BIT && REG(CLKSEL) == CLKSEL_SDR && REG(UHS_REG) == UHS_18V &&
	      REG(TMOUT) == TMOUT_MAX && REG(FIFOTH) == FIFOTH_SET && !REG(INTMASK));
	CHECK(REG(CLKDIV) == div && REG(PWREN) == 1 && REG(CLKENA) == (CLKEN_ON | CLKEN_LOW_PWR));
	CHECK(REG(RDDQS) == RDDQS_SET && REG(DLINE) == DLINE_SET);

	stop_status = 0x900;
	CHECK(!send(25, 4, false) && !send(18, 4, true));
	stop_status = 0x900 | BIT(19);
	CHECK(send(25, 4, false) && send(18, 4, true));
	CHECK(!send(24, 1, false));
	stop_status = 0x900 | BIT(31);
	CHECK(send(25, 4, false) && !send(18, 4, true));

	emmc_host_power(true);
	CHECK(emmc_en == 1 && card.power_control);
	emmc_host_power(false);
	CHECK(inputs == 11 && !emmc_en && !REG(CLKENA) && !(readl(CMU_GATE_IP_FSYS) & GATE_SDMMC0));
	emmc_host_power(true);
	CHECK(emmc_en == 1 && !emmc_host_init(&card) && pads == 22);

	stop_status = 0x900;
	resets = fifo_resets = 0;
	busy = true;
	CHECK(send(17, 1, true) && !send(13, 0, false));
	CHECK(!resets && fifo_resets);
	busy = false;
	CHECK(!send(17, 1, true));

	if (failures)
		printf("mshc_test: %d failures\n", failures);
	return failures != 0;
}
