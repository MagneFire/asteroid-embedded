/* The BG's SPI slave: what it tells the loader and the AP at the start,
 * its two rings, and the line to the AP. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "soc/qcc1110/spis.c"
#include "check.h"

#define REG(addr) regs[((addr) - SPIS_BASE) / 4]

static uint32_t regs[64], now;
static unsigned pads[64], ap_edges, consumed;
static bool ready_after_loader;

uint32_t time_us(void)
{
	return now += 10;
}

void delay_us(uint32_t duration_us)
{
	now += duration_us;
}

uint32_t readl(uint32_t addr)
{
	return REG(addr);
}

static void take_from_tx(unsigned count)
{
	REG(SPIS_TX_FILL) -= count << 16;
}

static void put_in_rx(unsigned count)
{
	REG(SPIS_RX_FILL) += count << 16;
}

void writel(uint32_t value, uint32_t addr)
{
	switch (addr) {
	case SPIS_TX_COMMIT:
		REG(SPIS_TX_FILL) += value << 16;
		break;
	case SPIS_RX_CONSUME:
		/* The hardware ignores more than there is. */
		CHECK(value <= REG(SPIS_RX_FILL) >> 16);
		REG(SPIS_RX_FILL) -= value << 16;
		consumed += value;
		break;
	case SPIS_CTRL:
		/* The hardware is on only once all of it is set up. */
		if (value & CTRL_ENABLE)
			CHECK(REG(SPIS_ACCESS) == 0x183 && REG(SPIS_LOADER_STATE) == 1u << 26 &&
			      REG(SPIS_LOADER_FLAGS) == 31u << 27 && REG(SPIS_MODE) == 1 &&
			      REG(SPIS_TX_FILL) == BG_FIFO_WORDS);
		REG(addr) = value;
		break;
	default:
		REG(addr) = value;
	}
}

void irq_attach(unsigned irq_id, void (*handler)(void))
{
	CHECK(irq_id == 28 && handler == spis_irq);
}

void gpio_set(unsigned gpio, unsigned value)
{
	if (gpio == PAD_AP_IRQ && value && !pads[gpio])
		ap_edges++;
	if (gpio == PAD_READY)
		ready_after_loader = pads[PAD_LOADER_IRQ];
	pads[gpio] = value;
}

void gpio_config(unsigned gpio, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	CHECK(!func && dir == GPIO_OUTPUT);
}

static void test_start(void)
{
	REG(SPIS_STATUS) = ST_IDLE;
	spis_init();
	CHECK(REG(SPIS_CTRL) == 0x111 && REG(SPIS_SLAVE_STATUS) == 0xf8000000);
	CHECK((REG(SPIS_HOST_IRQS) & 0x3ff) == 0x198 && REG(SPIS_IRQ_EN) == 7);
	CHECK(pads[PAD_LOADER_IRQ] && pads[PAD_READY] && ready_after_loader);
	CHECK(!pads[PAD_CRASHED] && !pads[PAD_AP_IRQ]);
	CHECK(spis_is_drained());
}

static void test_send(void)
{
	uint32_t words[BG_FIFO_WORDS];
	for (unsigned i = 0; i < BG_FIFO_WORDS; i++)
		words[i] = i;
	CHECK(!spis_send(words, 200) && ap_edges == 1 && pads[PAD_AP_IRQ]);
	CHECK(spis_send(words, 57) == -EBUSY && ap_edges == 1);
	/* The AP may be past its last look at the count. */
	CHECK(!spis_send(words, 56) && ap_edges == 2);
	spis_poll();
	CHECK(pads[PAD_AP_IRQ]);
	take_from_tx(256);
	spis_poll();
	CHECK(!pads[PAD_AP_IRQ] && spis_is_drained());
	CHECK(!spis_send(words + 100, 100) && tx_ring[0] == 100 && tx_ring[99] == 199);
	CHECK(!spis_send(words, 156) && !spis_is_drained());
	take_from_tx(100);
	CHECK(!spis_send(words + 7, 1) && tx_ring[0] == 7);
	take_from_tx(157);
	spis_poll();
	uint32_t fill = REG(SPIS_TX_FILL);
	REG(SPIS_TX_FILL) = 0xffff0000;
	CHECK(spis_send(words, 1) == -EBUSY);
	REG(SPIS_TX_FILL) = fill;
}

static void test_receive(void)
{
	uint32_t words[8];
	CHECK(!spis_receive(words, 8));
	for (unsigned i = 0; i < 8; i++)
		rx_ring[i] = 10 + i;
	put_in_rx(8);
	CHECK(spis_receive(words, 3) == 3 && words[2] == 12 && consumed == 3);
	CHECK(spis_receive(words, 8) == 5 && words[0] == 13 && consumed == 8);
	/* Round the end. */
	rx_at = BG_FIFO_WORDS - 1;
	rx_ring[BG_FIFO_WORDS - 1] = 1;
	rx_ring[0] = 2;
	put_in_rx(2);
	CHECK(spis_receive(words, 8) == 2 && words[0] == 1 && words[1] == 2);
	REG(SPIS_RX_FILL) = 0xffff0000;
	CHECK(!spis_receive(words, 8));
}

static void test_crash(void)
{
	spis_report_crash(3, 0x12345);
	uint32_t status = REG(SPIS_SLAVE_STATUS);
	CHECK((status & SLAVE_READY) == SLAVE_READY);
	CHECK(BG_CRASH_EXCEPTION(status) == 3 && BG_CRASH_ADDRESS(status) == 0x12345);
}

int main(void)
{
	test_start();
	test_send();
	test_receive();
	test_crash();
	printf("bg_spis_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
