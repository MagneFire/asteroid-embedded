/* The receiving side of the UARTDM against a fake FIFO, whose sender stops
 * while RFR is dropped. A pause in what it sends ends a transfer, and the
 * bytes after it belong to the next one. */
#include <stdio.h>
#include "check.h"
#include "soc/qcom/uart_dm.c"

#define UART      3
#define UART_BASE 0x3000
#define RX_LEVEL  (RFR_LEVEL * 4)

static const struct qcom_chip test_chip = { .uarts = { [UART - 1] = { .base = UART_BASE } } };
const struct qcom_chip *chip = &test_chip;
const struct qcom_chip chip_8026;

static uint8_t fifo[RX_FIFO_SIZE], next_sent, next_read;
static unsigned fifo_len, fifo_pos, transferred, snapshot, services;
static bool stale;
static uint32_t interrupt_mask;
static void (*service_irq)(void);

static uint32_t get_isr(void)
{
	return (stale ? ISR_RXSTALE : 0) | (fifo_len > RX_WATERMARK_WORDS * 4 ? ISR_RXLEV : 0);
}

uint32_t readl(uint32_t addr)
{
	uint32_t word = 0;
	switch (addr - UART_BASE) {
	case UART_DM_MISR:
		return get_isr() & interrupt_mask;
	case UART_DM_SR:
		return SR_TXEMT | (fifo_len ? SR_RXRDY : 0);
	case UART_DM_RX_TOTAL_SNAP:
		return snapshot;
	case UART_DM_RF:
		CHECK(fifo_len);
		for (unsigned i = 0; i < 4 && fifo_len; i++, fifo_len--) {
			word |= (uint32_t)fifo[fifo_pos] << 8 * i;
			fifo_pos = (fifo_pos + 1) % sizeof fifo;
		}
		return word;
	default:
		return 0;
	}
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == uarts[UART - 1].base + UART_DM_IMR)
		interrupt_mask = value;
	if (addr == uarts[UART - 1].base + UART_DM_CR && value == CR_RESET_STALE)
		stale = false;
}

void irq_attach(unsigned irq, void (*handler)(void))
{
	service_irq = handler;
}

void irq_detach(unsigned irq)
{
}

void irq_mask(unsigned irq)
{
}

void irq_unmask(unsigned irq)
{
}

void gpio_set(unsigned gpio, unsigned value)
{
}

void sched_irq(void)
{
}

/* An interrupt that does not clear would hold up the main loop. */
static void interrupt(void)
{
	for (unsigned i = 0; get_isr() & interrupt_mask; i++) {
		CHECK(i < 10);
		if (i >= 10)
			return;
		services++;
		service_irq();
	}
}

/* Ends with a pause, in whole words so that the next transfer starts
 * with a new one. */
static unsigned send(unsigned len)
{
	unsigned sent = 0;
	for (; sent < len && fifo_len < RX_LEVEL; sent++) {
		fifo[(fifo_pos + fifo_len++) % sizeof fifo] = next_sent++;
		transferred++;
		interrupt();
	}
	if (transferred && !stale) {
		snapshot = transferred;
		transferred = 0;
		stale = true;
	}
	interrupt();
	return sent;
}

static unsigned receive(unsigned max)
{
	uint8_t buf[64];
	unsigned total = 0, len;
	while (total < max &&
	       (len = uart_read(UART, buf, max - total < sizeof buf ? max - total : sizeof buf))) {
		for (unsigned i = 0; i < len; i++)
			CHECK(buf[i] == next_read++);
		total += len;
		interrupt();
	}
	return total;
}

int main(void)
{
	struct uart_stats stats;
	CHECK(!uart_init(UART, 0, 2, 3000000, true) && service_irq);
	CHECK(send(1002) == 1002 && receive(5000) == 1002);

	/* Nobody reads: the ring and then the FIFO fill, and the sender stops. */
	unsigned sent = send(10000), before = services;
	CHECK(sent > RING_SIZE - RX_FIFO_SIZE && sent <= RING_SIZE + RX_LEVEL);
	CHECK(!send(100) && services == before && !uart_is_idle(UART));

	/* Not before there is room for all of the FIFO. */
	CHECK(receive(1) == 1 && !interrupt_mask);
	CHECK(receive(10000) == sent - 1 && interrupt_mask && uart_is_idle(UART));

	/* The pause comes first, and more of the next transfer after it. */
	unsigned total = send(RING_SIZE - RX_FIFO_SIZE + 4);
	total += send(100);
	total += send(40);
	CHECK(!interrupt_mask && total == RING_SIZE - RX_FIFO_SIZE + 144);
	unsigned received = receive(10000);
	send(0);
	received += receive(10000);
	CHECK(received == total);
	CHECK(uart_is_idle(UART) && interrupt_mask);

	uart_get_stats(UART, &stats);
	CHECK(stats.rx_bytes == 1002 + sent + total && !uart_sum_errors(&stats) && stats.holds);
	if (failures)
		printf("qcom_uart_test: %d failures\n", failures);
	return failures != 0;
}
