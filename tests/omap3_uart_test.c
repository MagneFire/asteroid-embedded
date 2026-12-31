/* The receiving side of the OMAP3 UART against a fake FIFO. */
#include <stdio.h>
#include "check.h"
#include "soc/omap3/uart.c"

#define UART       2
#define FIFO_SIZE  64
#define HALT_LEVEL 60
#define RX_TRIGGER 8

static uint8_t fifo[FIFO_SIZE], next_sent, next_read;
static unsigned fifo_len, fifo_pos, services;
static uint32_t line_control, interrupts, flow_control, divisor;
static bool halted;
static void (*service_irq)(void);

uint16_t readw(uint32_t addr)
{
	uint32_t reg = addr - UART2_BASE;
	if (reg == LSR)
		return LSR_TX_ROOM | LSR_TX_EMPTY | (fifo_len ? LSR_RX : 0);
	if (reg == SYSS)
		return 1;
	if (reg == RHR && !(line_control & LCR_CONFIG_A)) {
		/* The chip answers this with a bus error. */
		CHECK(fifo_len);
		uint8_t value = fifo[fifo_pos];
		fifo_pos = (fifo_pos + 1) % FIFO_SIZE;
		if (!--fifo_len)
			halted = false;
		return value;
	}
	return 0;
}

void writew(uint16_t value, uint32_t addr)
{
	uint32_t reg = addr - UART2_BASE;
	if (reg == LCR)
		line_control = value;
	else if (reg == IER && !(line_control & LCR_CONFIG_A))
		interrupts = value;
	else if (reg == DLL && line_control & LCR_CONFIG_A)
		divisor = value;
	else if (reg == EFR && line_control == LCR_CONFIG_B)
		flow_control = value;
	else if (reg == FCR && line_control != LCR_CONFIG_B && value & 2)
		fifo_len = 0;
}

uint32_t readl(uint32_t addr)
{
	return 0;
}

void clock_enable(uint32_t module, uint32_t bits)
{
}

void clock_disable(uint32_t module, uint32_t bits)
{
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
	for (unsigned i = 0; fifo_len && interrupts & IER_RX; i++) {
		CHECK(i < 10);
		if (i >= 10)
			return;
		services++;
		service_irq();
	}
}

/* After a pause the UART interrupts below the trigger level too. */
static unsigned send(unsigned len)
{
	unsigned sent = 0;
	for (; sent < len && !halted; sent++) {
		fifo[(fifo_pos + fifo_len++) % FIFO_SIZE] = next_sent++;
		halted = fifo_len >= HALT_LEVEL;
		if (fifo_len >= RX_TRIGGER)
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
	CHECK(!uart_init(UART, 0, 0, 3000000, true) && service_irq && divisor == 1);
	CHECK(flow_control == (EFR_AUTO_RTS | EFR_AUTO_CTS) && interrupts == IER_RX);
	CHECK(send(1000) == 1000 && receive(5000) == 1000);

	unsigned sent = send(10000), before = services;
	CHECK(sent == RING - 1 + HALT_LEVEL && !interrupts);
	CHECK(!send(100) && services == before && !uart_is_idle(UART));

	CHECK(receive(1) == 1 && fifo_len == HALT_LEVEL - 1 && !interrupts && !send(100));
	CHECK(receive(10000) == sent - 1);
	CHECK(interrupts == IER_RX && uart_is_idle(UART));
	CHECK(send(1000) == 1000 && receive(5000) == 1000);

	uart_get_stats(UART, &stats);
	CHECK(stats.rx_bytes == sent + 2000 && !uart_sum_errors(&stats) && stats.holds == 1);

	send(10000);
	CHECK(!interrupts && !uart_set_baud(UART, 115200) && interrupts == IER_RX);
	CHECK(divisor == 26 && !fifo_len);
	if (failures)
		printf("omap3_uart_test: %d failures\n", failures);
	return failures != 0;
}
