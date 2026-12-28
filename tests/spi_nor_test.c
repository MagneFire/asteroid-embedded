#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "storage/spi_nor.h"
#include "check.h"

#define CHIP_SIZE (4u << 20)

static uint8_t mem[CHIP_SIZE];
static uint8_t chip_id[3] = { 0xc8, 0x60, 0x16 };
static bool asleep, wel, fail;
static unsigned busy, bad, wakes, sleeps, erases, programs, largest_read;
static uint32_t now_us, last_release_us;

uint32_t time_ms(void)
{
	return now_us / 1000;
}

void delay_us(uint32_t us)
{
	now_us += us;
}

static int chip(const uint8_t *hdr, unsigned hdr_len, const void *out_buf, void *in_buf,
		unsigned len)
{
	if (fail)
		return -EIO;
	uint32_t addr = hdr_len == 4 ? (uint32_t)hdr[1] << 16 | (uint32_t)hdr[2] << 8 | hdr[3] : 0;
	if (asleep) {
		if (hdr[0] == 0xab && hdr_len == 1 && !len) {
			asleep = false;
			wakes++;
			last_release_us = now_us;
		} else {
			bad++;
			if (in_buf)
				memset(in_buf, 0xff, len);
		}
		return 0;
	}
	if (now_us - last_release_us < 30 && hdr[0] != 0xab)
		bad++;
	if (hdr[0] == 0x05 && hdr_len == 1 && in_buf && len == 1) {
		*(uint8_t *)in_buf = (uint8_t)((busy ? 1 : 0) | (wel ? 2 : 0));
		if (busy)
			busy--;
		return 0;
	}
	if (busy) {
		bad++;
		return 0;
	}
	switch (hdr[0]) {
	case 0xab:
		break;
	case 0xb9:
		asleep = true;
		sleeps++;
		break;
	case 0x9f:
		if (hdr_len != 1 || !in_buf || len != 3)
			bad++;
		else
			memcpy(in_buf, chip_id, 3);
		break;
	case 0x06:
		wel = true;
		break;
	case 0x03:
		if (hdr_len != 4 || !in_buf || addr + len > CHIP_SIZE)
			bad++;
		else
			memcpy(in_buf, mem + addr, len);
		if (len > largest_read)
			largest_read = len;
		break;
	case 0x20:
		if (hdr_len != 4 || len || !wel || addr % SPI_NOR_SECTOR)
			bad++;
		else {
			memset(mem + addr, 0xff, SPI_NOR_SECTOR);
			erases++;
			busy = 3;
		}
		wel = false;
		break;
	case 0x02:
		if (hdr_len != 4 || !out_buf || !len || !wel ||
		    addr % SPI_NOR_PAGE + len > SPI_NOR_PAGE)
			bad++;
		else {
			for (unsigned i = 0; i < len; i++)
				mem[addr + i] &= ((const uint8_t *)out_buf)[i];
			programs++;
			busy = 2;
		}
		wel = false;
		break;
	default:
		bad++;
	}
	return 0;
}

static struct spi_nor nor = { .xfer = chip };

static void test_probe(void)
{
	asleep = true;
	CHECK(spi_nor_probe(&nor) == 0);
	CHECK(wakes == 1 && nor.size == CHIP_SIZE && nor.awake);
	CHECK(nor.jedec_id[0] == 0xc8 && nor.jedec_id[1] == 0x60 && nor.jedec_id[2] == 0x16);

	chip_id[0] = 0xef;
	chip_id[2] = 0x18;
	CHECK(spi_nor_probe(&nor) == 0 && nor.size == 16u << 20);
	chip_id[2] = 0x19;
	CHECK(spi_nor_probe(&nor) == -EINVAL && nor.size == 0);
	chip_id[2] = 0x15;
	CHECK(spi_nor_probe(&nor) == -ENODEV && nor.size == 0);
	chip_id[0] = 0xff;
	chip_id[2] = 0xff;
	CHECK(spi_nor_probe(&nor) == -ENODEV);
	chip_id[0] = 0x20;
	chip_id[2] = 0x16;
	CHECK(spi_nor_probe(&nor) == -ENODEV);
	CHECK(spi_nor_read(&nor, 0, mem, 1) == -EINVAL);

	chip_id[0] = 0xc8;
	CHECK(spi_nor_probe(&nor) == 0 && nor.size == CHIP_SIZE);
	CHECK(bad == 0);
}

static void test_read_write(void)
{
	static uint8_t src[3 * SPI_NOR_SECTOR], back[3 * SPI_NOR_SECTOR];
	memset(mem, 0xff, sizeof(mem));
	for (unsigned i = 0; i < sizeof(src); i++)
		src[i] = (uint8_t)(i * 7 + (i >> 8));

	programs = 0;
	CHECK(spi_nor_write(&nor, 0x1063, src, 1000) == 0);
	CHECK(programs == 5);
	CHECK(mem[0x1062] == 0xff && mem[0x1063 + 1000] == 0xff);
	CHECK(spi_nor_read(&nor, 0x1063, back, 1000) == 0);
	CHECK(!memcmp(src, back, 1000));

	largest_read = 0;
	CHECK(spi_nor_read(&nor, 0x1000, back, sizeof(back)) == 0);
	CHECK(largest_read <= 4095);
	CHECK(!memcmp(back, mem + 0x1000, sizeof(back)));

	CHECK(spi_nor_write(&nor, CHIP_SIZE - 1, src + 1, 1) == 0);
	CHECK(spi_nor_read(&nor, CHIP_SIZE - 1, back, 1) == 0 && back[0] == src[1]);
	CHECK(spi_nor_read(&nor, CHIP_SIZE - 1, back, 2) == -EINVAL);
	CHECK(spi_nor_read(&nor, CHIP_SIZE + 1, back, 0) == -EINVAL);
	CHECK(spi_nor_write(&nor, CHIP_SIZE, src, 1) == -EINVAL);
	CHECK(spi_nor_read(&nor, 0xfffffff0u, back, 0x20) == -EINVAL);
	CHECK(spi_nor_read(&nor, 0, back, 0) == 0 && spi_nor_write(&nor, 0, src, 0) == 0);
	CHECK(bad == 0);
}

static void test_erase(void)
{
	memset(mem, 0x00, 4 * SPI_NOR_SECTOR);
	erases = 0;
	CHECK(spi_nor_erase(&nor, SPI_NOR_SECTOR, 2 * SPI_NOR_SECTOR) == 0);
	CHECK(erases == 2);
	CHECK(mem[SPI_NOR_SECTOR - 1] == 0x00 && mem[SPI_NOR_SECTOR] == 0xff);
	CHECK(mem[3 * SPI_NOR_SECTOR - 1] == 0xff && mem[3 * SPI_NOR_SECTOR] == 0x00);
	CHECK(spi_nor_erase(&nor, 100, SPI_NOR_SECTOR) == -EINVAL);
	CHECK(spi_nor_erase(&nor, 0, 100) == -EINVAL);
	CHECK(spi_nor_erase(&nor, CHIP_SIZE, SPI_NOR_SECTOR) == -EINVAL);
	CHECK(spi_nor_erase(&nor, CHIP_SIZE - SPI_NOR_SECTOR, SPI_NOR_SECTOR) == 0);
	CHECK(erases == 3 && bad == 0);
}

static void test_sleep(void)
{
	uint8_t data[4];
	memset(mem, 0xa5, 16);
	wakes = sleeps = 0;
	CHECK(spi_nor_power_down(&nor) == 0 && asleep && !nor.awake);
	CHECK(spi_nor_power_down(&nor) == 0 && sleeps == 1);
	CHECK(spi_nor_read(&nor, 0, data, 4) == 0 && data[3] == 0xa5);
	CHECK(wakes == 1 && !asleep && nor.awake);
	CHECK(spi_nor_read(&nor, 4, data, 4) == 0 && wakes == 1);
	CHECK(spi_nor_power_down(&nor) == 0);
	CHECK(spi_nor_erase(&nor, 0, SPI_NOR_SECTOR) == 0 && wakes == 2);
	CHECK(spi_nor_power_down(&nor) == 0);
	CHECK(spi_nor_write(&nor, 0, data, 4) == 0 && wakes == 3);
	CHECK(bad == 0);
}

static void test_errors(void)
{
	uint8_t data[4] = { 0 };
	busy = ~0u;
	CHECK(spi_nor_erase(&nor, 0, SPI_NOR_SECTOR) == -ETIMEDOUT);
	busy = 0;
	wel = false;

	fail = true;
	CHECK(spi_nor_read(&nor, 0, data, 4) == -EIO);
	CHECK(spi_nor_write(&nor, 0, data, 4) == -EIO);
	CHECK(spi_nor_erase(&nor, 0, SPI_NOR_SECTOR) == -EIO);
	CHECK(spi_nor_power_down(&nor) == -EIO && nor.awake);
	CHECK(spi_nor_probe(&nor) == -EIO && nor.size == 0);
	fail = false;
}

int main(void)
{
	test_probe();
	test_read_write();
	test_erase();
	test_sleep();
	test_errors();
	if (failures)
		return 1;
	puts("spi_nor_test: ok");
	return 0;
}
