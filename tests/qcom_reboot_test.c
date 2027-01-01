/* What a reset tells the bootloader, in IMEM and in the PMIC's spare PON
 * bits: the APQ8026 has only the first. */
#include <setjmp.h>
#include <stdio.h>

static void take_fault(uint32_t lr_value)
{
}

#define fault_record(kind, pc_value, lr_value, sp_value, stacked) take_fault(lr_value)
#include "soc/qcom/reboot.c"
#include "check.h"

static struct board test_board;
const struct board *board = &test_board;
static struct qcom_chip test_chip = { .imem = 0x08600000, .ps_hold = 0x004ab000 };
const struct qcom_chip *chip = &test_chip;
const struct qcom_chip chip_429 = { .imem = 0x08600000,
				    .ps_hold = 0x004ab000,
				    .pon_restart_reason = true };
uint32_t phys_offset;
bool reboot_for_fault;

static jmp_buf reset;
static uint32_t imem_reason;
static uint8_t pon_spare;
static unsigned pon_writes, hard_resets;
static bool power_off_armed, has_record;

uint32_t readl(uint32_t address)
{
	return 0;
}

void writel(uint32_t value, uint32_t address)
{
	if (address == test_chip.imem + 0x65c)
		imem_reason = value;
	if (address == test_chip.ps_hold)
		longjmp(reset, 1);
}

uint8_t pmic_read(uint32_t addr)
{
	CHECK(addr == 0x88f);
	return pon_spare;
}

void pmic_write(uint32_t addr, uint8_t value)
{
	CHECK(addr == 0x88f);
	pon_spare = value;
	pon_writes++;
}

bool pmic_is_power_off_armed(void)
{
	return power_off_armed;
}

void pmic_arm_hard_reset(void)
{
	hard_resets++;
}

bool log_has_record(void)
{
	return has_record;
}

void irq_disable(void)
{
}

int scm_wdog_debug_disable(void)
{
	return 0;
}

void scm_psci_power_off(void)
{
}

void scm_psci_reset(void)
{
}

void log_export(volatile uint8_t *region, const struct ramoops_layout *layout)
{
}

void dcache_clean_invalidate_all(void)
{
}

void wdt_arm(uint32_t bark_ms, uint32_t bite_ms, void (*bark)(void))
{
}

void settings_flush(void)
{
}

void events_flush(void)
{
}

void hub_power_off(void)
{
}

void boot_stage(uint32_t tag)
{
}

static void fill_reasons(void)
{
	imem_reason = 0x12345678;
	pon_spare = 0xff;
	pon_writes = 0;
	hard_resets = 0;
}

static void reboot_to(const char *name)
{
	reboot_set_target(name);
	fill_reasons();
	if (!setjmp(reset))
		reboot();
}

int main(void)
{
	reboot_to("recovery");
	CHECK(imem_reason == 0x77665502 && !pon_writes);
	fill_reasons();
	reboot_reason_fastboot();
	CHECK(imem_reason == 0x77665500 && !pon_writes);

	test_chip.pon_restart_reason = true;
	reboot_to("recovery");
	CHECK(imem_reason == 0x77665502 && pon_spare == 0x07 && pon_writes == 1);
	reboot_to("bootloader");
	CHECK(imem_reason == 0x77665500 && pon_spare == 0x0b);
	/* Neither may keep an earlier reason. */
	reboot_to("");
	CHECK(imem_reason == 0 && pon_spare == 0x03);
	reboot_to("recovery-please");
	CHECK(imem_reason == 0 && pon_spare == 0x03);

	test_board.pon_reboot_reason = 0x3f;
	reboot_to("");
	CHECK(imem_reason == 0 && pon_spare == 0xff);
	reboot_to("recovery");
	CHECK(imem_reason == 0x77665502 && pon_spare == 0x07);
	power_off_armed = true;
	reboot_to("");
	CHECK(imem_reason == 0 && pon_spare == 0x03);
	power_off_armed = false;
	test_board.pon_reboot_reason = 0;

	test_board.crash_to_fastboot = true;
	reboot_for_fault = true;
	reboot_to("");
	CHECK(imem_reason == 0x77665500 && pon_spare == 0x0b);
	reboot_for_fault = false;

	/* The APQ8009W only sets the PMIC's reason for a reboot, the SDA429W
	 * at startup too. */
	fill_reasons();
	reboot_reason_fastboot();
	CHECK(imem_reason == 0x77665500 && pon_spare == 0xff && !pon_writes);
	reboot_to("");
	CHECK(!hard_resets);
	chip = &chip_429;
	fill_reasons();
	reboot_reason_fastboot();
	CHECK(imem_reason == 0x77665500 && pon_spare == 0x0b && pon_writes == 1);
	reboot_to("");
	CHECK(imem_reason == 0 && pon_spare == 0x03 && hard_resets == 1);
	reboot_to("recovery");
	CHECK(pon_spare == 0x07 && hard_resets == 1);

	/* A crash has to keep its record, and a power off is no reset. */
	has_record = true;
	reboot_to("");
	CHECK(!hard_resets);
	has_record = false;
	power_off_armed = true;
	reboot_to("");
	CHECK(!hard_resets);
	power_off_armed = false;
	fill_reasons();
	if (!setjmp(reset))
		reboot_fatal("test");
	CHECK(pon_spare == 0x0b && !hard_resets);
	printf("qcom_reboot_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
