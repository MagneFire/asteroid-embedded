/* The Apollo3's IOM command queue: iom.c against a played SPI master
 * that runs the queue a pair at a time as its status is read, and keeps
 * what comes out on the wire. */
#include <string.h>
#include "check.h"

#define BUS     5
#define REG(at) (IOM_BASE(BUS) + (at))

uint32_t cpu_hz = CORE_HZ;

static uint32_t regs[0x120], now, fetched, early;
/* Each byte out, with bit 8 the data/command line, 9 the end of a
 * select. */
static uint16_t wire[8192];
static unsigned wired, fail_at, stuck;
static uint8_t large[4092];

static uint32_t *reg(uint32_t addr)
{
	return &regs[(addr - IOM_BASE(BUS)) / 4];
}

/* The 32 bits of an address that a register holds, as a pointer. */
static const void *at(uint32_t addr)
{
	uintptr_t near = (uintptr_t)large;
	return (const void *)(near + (uintptr_t)(int32_t)(addr - (uint32_t)near));
}

static void send(uint32_t cmd)
{
	unsigned len = cmd >> 8 & 0xfff;
	bool dcx = *reg(REG(0x21c)) == 0x11;
	if (cmd >> 5 & 3)
		wire[wired++] = (uint16_t)(cmd >> 24 | (dcx ? 0 : 0x100));
	const uint8_t *data = at(*reg(REG(0x28c)));
	early += *reg(REG(0x280)) != 0x103 || *reg(REG(0x288)) != len;
	for (unsigned i = 0; i < len; i++)
		wire[wired++] = data[i] | 0x100;
	wire[wired - 1] |= 0x200;
	early += (cmd & 0x9f) != 1 || (cmd >> 20 & 7) != 3;
}

static void put(uint32_t addr, uint32_t value)
{
	/* The DMA's address and length are set with it off. */
	if (addr == REG(0x288) || addr == REG(0x28c))
		early += *reg(REG(0x280)) & 1;
	if (addr == REG(0x208)) {
		*reg(REG(0x204)) &= ~value;
		return;
	}
	*reg(addr) = value;
	if (addr == REG(0x218))
		send(value);
}

static void run_queue(void)
{
	if (!(*reg(REG(0x294)) & 1) || stuck)
		return;
	const uint32_t *pair = at(*reg(REG(0x298)));
	*reg(REG(0x298)) += 8;
	fetched++;
	if (fetched == fail_at) {
		*reg(REG(0x204)) |= BIT(11);
		stuck = 1;
		return;
	}
	put(pair[0], pair[1]);
}

uint32_t readl(uint32_t addr)
{
	if (addr < IOM_BASE(BUS) || addr >= IOM_BASE(BUS) + sizeof regs)
		return 0;
	if (addr == REG(0x2b4))
		return BIT(2);
	if (addr == REG(0x294))
		run_queue();
	return *reg(addr);
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr >= IOM_BASE(BUS) && addr < IOM_BASE(BUS) + sizeof regs)
		put(addr, value);
}

void dsb(void)
{
}

void dmb(void)
{
}

uint32_t irq_save(void)
{
	return 0;
}

void irq_restore(uint32_t flags)
{
}

uint32_t time_us(void)
{
	return now += 30;
}

void delay_us(uint32_t us)
{
	now += us;
}

void gpio_config(unsigned pin, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
}

void gpio_set(unsigned pin, unsigned level)
{
}

unsigned gpio_get(unsigned pin)
{
	return 1;
}

void pad_config(unsigned pad, unsigned func, unsigned flags)
{
}

static void add_window(uint8_t row)
{
	uint8_t rows[4] = { 0, row, 1, 0xdb };
	CHECK(!iom_queue_write(BUS, 3, 0x2b, rows, sizeof rows));
	CHECK(!iom_queue_write(BUS, 3, 0x2c, large, sizeof large));
}

int main(void)
{
	for (unsigned i = 0; i < sizeof large; i++)
		large[i] = (uint8_t)(i * 7);
	CHECK(!iom_spi_init(BUS, 48000000, 3));
	CHECK(iom_queue_run(BUS, 0) < 0 && !iom_spi_busy(BUS));

	add_window(8);
	CHECK(!wired && !iom_queue_run(BUS, 0) && iom_spi_busy(BUS));
	/* The next one is made while this one runs. */
	add_window(16);
	CHECK(!iom_spi_wait(BUS) && !iom_spi_busy(BUS) && !early && !*reg(REG(0x21c)));
	const uint16_t start[] = { 0x2b, 0x100, 0x108, 0x101, 0x3db, 0x2c, 0x100, 0x107 };
	CHECK(wired == 5 + 1 + sizeof large && !memcmp(wire, start, sizeof start));
	/* One select from the command to the end of its data. */
	unsigned ends = 0;
	for (unsigned i = 5; i < wired; i++)
		ends += wire[i] >> 9;
	CHECK(ends == 1 && wire[wired - 1] >> 9);
	wired = 0;
	CHECK(!iom_queue_run(BUS, 0) && !iom_spi_wait(BUS) && wire[2] == 0x110);

	/* As many as fit, and no more. */
	wired = 0;
	uint8_t byte = 1;
	for (unsigned i = 0; i < QUEUE_WRITES; i++)
		CHECK(!iom_queue_write(BUS, 3, 0x70, &byte, 1));
	CHECK(iom_queue_write(BUS, 3, 0x70, &byte, 1) < 0);
	CHECK(!iom_queue_run(BUS, 0) && !iom_spi_wait(BUS) && wired == 2 * QUEUE_WRITES);

	/* An error stops the queue, and the next one runs again. */
	add_window(8);
	fail_at = fetched + 7;
	CHECK(!iom_queue_run(BUS, 0) && iom_spi_wait(BUS) < 0);
	CHECK(!*reg(REG(0x294)) && !*reg(REG(0x21c)) && !iom_spi_busy(BUS));
	/* So does one that never ends. */
	add_window(8);
	CHECK(!iom_queue_run(BUS, 0));
	uint32_t before = now;
	CHECK(iom_spi_wait(BUS) < 0 && now - before < 200000 && !*reg(REG(0x294)));
	/* What was added is dropped with the error before it. */
	add_window(8);
	CHECK(!iom_queue_run(BUS, 0));
	add_window(16);
	CHECK(iom_queue_run(BUS, 0) < 0 && iom_queue_run(BUS, 0) < 0);
	stuck = wired = 0;
	add_window(24);
	CHECK(!iom_queue_run(BUS, 0) && !iom_spi_wait(BUS) && wire[2] == 0x118 && !early);

	if (failures)
		printf("apollo3_iom_test: %d failures\n", failures);
	else
		printf("apollo3_iom_test: ok\n");
	return failures != 0;
}
