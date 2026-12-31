/* The receiving side of the Exynos UART against a fake FIFO. */
#include <stdio.h>
#include "check.h"
#include "soc/exynos3250/uart.c"

#define RTS_LEVEL (FIFO_SIZE - FIFO_SIZE / 8)

static uint8_t fifo[FIFO_SIZE], next_sent, next_read;
static unsigned fifo_len, fifo_pos, services;
static uint32_t interrupt_mask = UINT_ALL, afc;
static void (*service_irq)(void);

uint32_t readl(uint32_t addr)
{
	if (addr == UART_BASE(0) + UFSTAT)
		return fifo_len == FIFO_SIZE ? UFSTAT_RX_FULL : fifo_len;
	if (addr == UART_BASE(0) + URXH) {
		CHECK(fifo_len);
		uint8_t value = fifo[fifo_pos];
		fifo_pos = (fifo_pos + 1) % FIFO_SIZE;
		fifo_len--;
		return value;
	}
	if (addr == UART_BASE(0) + UTRSTAT)
		return UTRSTAT_TX_EMPTY;
	if (addr == UART_BASE(0) + UINTP)
		return UINT_RX;
	return 0;
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == UART_BASE(0) + UINTM)
		interrupt_mask = value;
	if (addr == UART_BASE(0) + UMCON)
		afc = value & UMCON_AFC;
}

uint32_t cmu_read_mpll_pre_hz(void)
{
	return 800000000;
}

void irq_attach(unsigned irq, void (*handler)(void))
{
	service_irq = handler;
}

void irq_detach(unsigned irq)
{
	service_irq = NULL;
}

void irq_mask(unsigned irq)
{
}

void sched_irq(void)
{
}

void delay_us(uint32_t duration_us)
{
}

static void interrupt(void)
{
	for (unsigned i = 0; fifo_len && !(interrupt_mask & UINT_RX); i++) {
		CHECK(i < 10);
		if (i >= 10)
			return;
		services++;
		service_irq();
	}
}

static unsigned send(unsigned len)
{
	unsigned sent = 0;
	for (; sent < len && fifo_len < RTS_LEVEL; sent++) {
		fifo[(fifo_pos + fifo_len++) % FIFO_SIZE] = next_sent++;
		if (fifo_len == FIFO_SIZE / 4)
			interrupt();
	}
	interrupt();
	return sent;
}

static unsigned receive(unsigned max)
{
	uint8_t buf[64];
	unsigned total = 0, len;
	while (total < max &&
	       (len = uart_read(0, buf, max - total < sizeof buf ? max - total : sizeof buf))) {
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
	CHECK(!uart_init(0, 0, 2, 3000000, true) && afc && service_irq);
	CHECK(send(1000) == 1000 && receive(5000) == 1000);

	unsigned sent = send(10000), before = services;
	CHECK(sent == RING - 1 + RTS_LEVEL);
	CHECK(!send(100) && services == before && !uart_is_idle(0));

	CHECK(receive(1) == 1 && fifo_len == RTS_LEVEL - 1 && (interrupt_mask & UINT_RX));
	CHECK(send(100) == 1);
	CHECK(receive(10000) == sent);
	CHECK(!(interrupt_mask & UINT_RX) && uart_is_idle(0));

	CHECK(send(1000) == 1000 && receive(5000) == 1000);
	uart_get_stats(0, &stats);
	CHECK(stats.rx_bytes == sent + 2001 && !uart_sum_errors(&stats) && stats.holds);
	if (failures)
		printf("exynos_uart_test: %d failures\n", failures);
	return failures != 0;
}
