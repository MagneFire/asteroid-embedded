/* The BG's SPI slave: what it tells the loader and the AP at the start,
 * its two rings, and the line to the AP. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "soc/qcc1110/spis.c"
#include "check.h"

#define REG(addr) regs[((addr) - SPIS_BASE) / 4]

static uint32_t regs[64], now, gates = GATE_SLAVES;
static unsigned pads[64], ap_edges, consumed;
static bool ready_after_loader, attached, cs_low, cs_low_after_arming;
static unsigned cs_func = PAD_FUNC_BUS, cs_waits, status_writes;
static void (*cs_irq)(unsigned pad);
static bool cs_irq_enabled, clock_runs = true;

uint32_t time_us(void)
{
	return now += 10;
}

void delay_us(uint32_t duration_us)
{
	now += duration_us;
	clock_runs = gates & GATE_SLAVES;
}

uint32_t readl(uint32_t addr)
{
	if (addr == CLK_GATES)
		return gates;
	/* A register without its clock faults. */
	CHECK(gates & GATE_SLAVES);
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
	if (addr == CLK_GATES) {
		clock_runs = clock_runs && (value & GATE_SLAVES);
		gates = value;
		return;
	}
	CHECK((gates & GATE_SLAVES) && clock_runs);
	/* Only between the AP's transfers. */
	if (addr == SPIS_SLAVE_STATUS) {
		CHECK(REG(SPIS_STATUS) & ST_IDLE);
		status_writes++;
	}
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
	attached = true;
}

void irq_mask(unsigned irq_id)
{
	CHECK(irq_id == 28);
	attached = false;
}

unsigned gpio_get(unsigned gpio)
{
	CHECK(gpio == PAD_AP_CS && !cs_func);
	if (cs_waits && !--cs_waits)
		cs_low = false;
	return !cs_low;
}

void gpio_irq_config(unsigned gpio, unsigned type, void (*irq_fn)(unsigned gpio))
{
	CHECK(gpio == PAD_AP_CS && !cs_func && type == GPIO_IRQ_EDGE_BOTH);
	cs_irq = irq_fn;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	CHECK(gpio == PAD_AP_CS);
	cs_irq_enabled = enabled;
	if (enabled && cs_low_after_arming)
		cs_low = true;
}

void gpio_irq_ack(unsigned gpio)
{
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
	if (gpio == PAD_AP_CS) {
		CHECK(dir == GPIO_INPUT && pull == GPIO_PULL_NONE);
		/* Not onto the bus in the middle of a transfer. */
		CHECK(!func || !cs_low);
		cs_func = func;
		return;
	}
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

/* Steps of 1 ms for so long, as the main loop may take them. */
static void step_for(uint32_t *now_t, uint32_t duration_ms)
{
	while (duration_ms--)
		spis_step_suspend(++*now_t);
}

static bool is_on(void)
{
	return !spis_is_suspended() && (gates & GATE_SLAVES) && attached && cs_func &&
	       !cs_irq_enabled && REG(SPIS_CTRL) == 0x111 && REG(SPIS_IRQ_EN) == 7 &&
	       REG(SPIS_SLAVE_STATUS) == SLAVE_READY;
}

static bool is_off(void)
{
	return spis_is_suspended() && !(gates & GATE_SLAVES) && !attached && !cs_func &&
	       cs_irq_enabled && !REG(SPIS_CTRL) && !REG(SPIS_IRQ_EN) && !REG(SPIS_SLAVE_STATUS);
}

static void suspend_now(uint32_t *now_t)
{
	step_for(now_t, LINGER_MS + CLOSING_MS + 2);
	CHECK(is_off());
}

static void test_guards(void)
{
	uint32_t now_t = 1000, words[4] = { 1, 2, 3, 4 };
	REG(SPIS_RX_FILL) = BG_FIFO_WORDS;
	REG(SPIS_TX_FILL) = BG_FIFO_WORDS;
	spis_step_suspend(now_t);
	step_for(&now_t, LINGER_MS - 1);
	CHECK(is_on());
	/* The AP is told first, and can still finish what it has begun. */
	step_for(&now_t, 1);
	CHECK(!spis_is_suspended() && !REG(SPIS_SLAVE_STATUS) && REG(SPIS_CTRL) == 0x111);
	step_for(&now_t, CLOSING_MS - 1);
	put_in_rx(2);
	step_for(&now_t, 1);
	CHECK(is_on());
	step_for(&now_t, 1000);
	CHECK(is_on() && spis_receive(words, 4) == 2);
	/* The words may be gone by then, but not the interrupt. */
	step_for(&now_t, LINGER_MS);
	CHECK(!REG(SPIS_SLAVE_STATUS));
	spis_irq();
	step_for(&now_t, 1);
	CHECK(is_on());
	/* Unread words, the line that is still up, and a transfer. */
	CHECK(!spis_send(words, 1));
	step_for(&now_t, 1000);
	CHECK(is_on());
	take_from_tx(1);
	step_for(&now_t, 1000);
	CHECK(is_on());
	spis_poll();
	REG(SPIS_STATUS) = 0;
	now_t += 1000;
	status_writes = 0;
	step_for(&now_t, 1000);
	CHECK(!status_writes && !spis_is_suspended());
	REG(SPIS_STATUS) = ST_IDLE;
	suspend_now(&now_t);
}

static void test_suspended(void)
{
	uint32_t now_t = 100000, words[4] = { 5, 6, 7, 8 };
	/* None of these may touch the registers, which have no clock. */
	CHECK(is_off() && !spis_receive(words, 4) && spis_is_drained());
	spis_poll();
	step_for(&now_t, 1000);
	CHECK(is_off());

	/* The AP comes: its transfer is let through before the slave is on. */
	cs_low = true;
	cs_waits = 3;
	cs_irq(PAD_AP_CS);
	CHECK(!cs_irq_enabled && spis_is_suspended());
	tx_at = rx_at = 9;
	CHECK(!spis_receive(words, 4) && is_on() && !cs_waits && !tx_at && !rx_at);
	rx_ring[0] = 77;
	put_in_rx(1);
	CHECK(spis_receive(words, 4) == 1 && words[0] == 77);

	/* Something to send brings it back too. */
	spis_step_suspend(now_t);
	suspend_now(&now_t);
	ap_edges = 0;
	CHECK(!spis_send(words, 2) && is_on() && ap_edges == 1 && !spis_is_drained());
	take_from_tx(2);
	spis_poll();

	/* While the AP is told, without a suspend. */
	spis_step_suspend(now_t);
	step_for(&now_t, LINGER_MS);
	CHECK(!REG(SPIS_SLAVE_STATUS));
	spis_wake();
	CHECK(is_on());

	/* The select fell just before its pad could interrupt. */
	spis_step_suspend(now_t);
	cs_low_after_arming = true;
	cs_waits = 4;
	step_for(&now_t, LINGER_MS + CLOSING_MS);
	CHECK(is_on() && !cs_low);
	cs_low_after_arming = false;
	spis_step_suspend(now_t);
	suspend_now(&now_t);
}

static void test_crash(void)
{
	spis_report_crash(3, 0x12345);
	uint32_t status = REG(SPIS_SLAVE_STATUS);
	CHECK(!spis_is_suspended() && REG(SPIS_CTRL) == 0x111);
	CHECK((status & SLAVE_READY) == SLAVE_READY);
	CHECK(BG_CRASH_EXCEPTION(status) == 3 && BG_CRASH_ADDRESS(status) == 0x12345);
}

int main(void)
{
	test_start();
	test_send();
	test_receive();
	test_guards();
	test_suspended();
	test_crash();
	printf("bg_spis_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
