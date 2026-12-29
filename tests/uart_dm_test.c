/* The BLSP UARTs' tables: the registers, the interrupt and the pins each
 * port takes, and which rails a chip may vote on. */
#include <string.h>
#include "asteroid.h"
#include "sched.h"
#include "check.h"

#define IO(address)   (0x40000000u + (address))
#define GCC_8009      IO(0x01800000)
#define UART_SR       0x0a4
#define SR_TXEMT      (1u << 3)
#define MAX_REGISTERS 64
#define FLOW_PINS     4
#define NO_IRQ        0

static struct {
	uint32_t address, value;
} registers[MAX_REGISTERS];

static unsigned register_count;
static unsigned attached_irq, first_pin, pins_configured, pin_func, pin_drive;

static uint32_t *find(uint32_t address)
{
	for (unsigned i = 0; i < register_count; i++)
		if (registers[i].address == address)
			return &registers[i].value;
	if (register_count == MAX_REGISTERS) {
		CHECK(!"too many registers");
		return &registers[0].value;
	}
	registers[register_count].address = address;
	registers[register_count].value = 0;
	return &registers[register_count++].value;
}

uint32_t readl(uint32_t address)
{
	uint32_t value = *find(address);
	if (address == chip->gcc + chip->gpll0_status)
		return chip->gpll0_ready;
	if ((address & 0xfff) == UART_SR && address >= IO(0x07000000))
		return SR_TXEMT;
	for (unsigned i = 0; i < ARRAY_SIZE(chip->uarts); i++)
		if (chip->uarts[i].base && address == chip->gcc + chip->uarts[i].rcgr)
			return value & ~1u;
	return value;
}

void writel(uint32_t value, uint32_t address)
{
	*find(address) = value;
}

void dsb(void)
{
}

void dmb(void)
{
}

void sched_irq(void)
{
}

void irq_attach(unsigned irq_id, void (*handler_fn)(void))
{
	attached_irq = irq_id;
}

void irq_detach(unsigned irq_id)
{
	CHECK(irq_id == attached_irq);
	attached_irq = NO_IRQ;
}

void irq_mask(unsigned irq_id)
{
}

void irq_unmask(unsigned irq_id)
{
}

void gpio_set(unsigned gpio, unsigned value)
{
}

void gpio_config(unsigned gpio, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	if (!pins_configured++)
		first_pin = gpio;
	CHECK(gpio == first_pin + pins_configured - 1 && pull == GPIO_PULL_NONE);
	pin_func = func;
	pin_drive = drive_ma;
}

static int start_port(const struct qcom_chip *soc, unsigned port, unsigned gpio, unsigned func)
{
	chip = soc;
	register_count = pins_configured = 0;
	attached_irq = NO_IRQ;
	return uart_init(port, gpio, func, 115200, true);
}

static void test_second_blsp(void)
{
	CHECK(!start_port(&chip_429, 6, 20, 2));
	CHECK(attached_irq == 339 && first_pin == 20 && pins_configured == FLOW_PINS &&
	      pin_func == 2 && pin_drive == 2);
	CHECK(*find(GCC_8009 + 0x45004) == 1u << 20);
	CHECK(*find(GCC_8009 + 0xd02c) == 1 && *find(GCC_8009 + 0xd034) & 1);
	CHECK(*find(IO(0x07af0000) + 0x0a0) == 0xcc);
	CHECK(!uart_set_baud(6, 3000000));
	/* 800 MHz * 3 / 50, sixteen times the rate. */
	CHECK(*find(GCC_8009 + 0xd03c) == 3 && *find(GCC_8009 + 0xd040) == ~47u &&
	      *find(IO(0x07af0000) + 0x0a0) == 0xff);
}

static void test_first_blsp(void)
{
	CHECK(!start_port(&chip_429, 1, 0, 2));
	CHECK(attached_irq == 139 && pins_configured == FLOW_PINS && pin_drive == 8);
	CHECK(*find(GCC_8009 + 0x45004) == 1u << 10 && *find(GCC_8009 + 0x203c) == 1);
	CHECK(!start_port(&chip_429, 2, 4, 2));
	CHECK(attached_irq == 140 && first_pin == 4 && pins_configured == FLOW_PINS);
	CHECK(start_port(&chip_429, 3, 0, 2) == -EINVAL &&
	      start_port(&chip_429, 0, 0, 2) == -EINVAL &&
	      start_port(&chip_429, 7, 0, 2) == -EINVAL);
	CHECK(start_port(&chip_8009, 6, 0, 2) == -EINVAL);

	for (unsigned i = 0; i < 6; i++) {
		CHECK(chip_8026.uarts[i].base == 0xf991d000 + i * 0x1000 &&
		      chip_8026.uarts[i].irq == 139 + i &&
		      chip_8026.uarts[i].cbcr == 0x684 + i * 0x80 &&
		      chip_8026.uarts[i].rcgr == 0x68c + i * 0x80 &&
		      chip_8026.uarts[i].ahb_vote == chip_8026.blsp_vote_bit);
	}
	for (unsigned i = 0; i < 2; i++)
		CHECK(chip_8009.uarts[i].base == IO(0x078af000) + i * 0x1000 &&
		      chip_8009.uarts[i].irq == 139 + i &&
		      chip_8009.uarts[i].ahb_vote == chip_8009.blsp_vote_bit);
}

static void test_rails(void)
{
	chip = &chip_429;
	for (unsigned rail = 0; rail < 32; rail++) {
		CHECK(chip_can_vote_rail(RPM_SMPA, rail) == (rail == 5));
		CHECK(!chip_can_vote_rail(RPM_LDOA, rail) && !chip_can_vote_rail(RPM_VSA, rail));
	}
	chip = &chip_8009;
	CHECK(chip_can_vote_rail(RPM_SMPA, 2) && chip_can_vote_rail(RPM_LDOA, 5));
	chip = &chip_8026;
	CHECK(chip_can_vote_rail(RPM_LDOA, 5) && chip_can_vote_rail(RPM_VSA, 1));
}

int main(void)
{
	test_second_blsp();
	test_first_blsp();
	test_rails();
	puts(failures ? "uart_dm_test: FAILED" : "uart_dm_test: ok");
	return failures != 0;
}
