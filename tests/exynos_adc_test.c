#include <stdio.h>
#include "check.h"
#include "soc/exynos3250/adc.c"

static uint32_t con2, int_status, now;
static unsigned starts, lose_con2, answers;
static bool powered, gated_on, stuck;

uint32_t time_us(void)
{
	return now += 10;
}

uint32_t irq_save(void)
{
	return 0;
}

void irq_restore(uint32_t flags)
{
}

void dsb(void)
{
}

uint32_t readl(uint32_t a)
{
	if (a == CON2)
		return con2;
	if (a == INT_STATUS)
		return int_status;
	if (a == DAT)
		return starts == 1 ? 196 : 1076;
	return 0;
}

void writel(uint32_t v, uint32_t a)
{
	if (a == PMU_ADC_PHY) {
		powered = v;
	} else if (a == CMU_GATE_IP_FSYS) {
		gated_on = v & GATE_TSADC;
	} else if (a == CON2) {
		if (v && lose_con2)
			lose_con2--;
		else
			con2 = v;
	} else if (a == INT_STATUS) {
		int_status &= ~v;
	} else if (a == CON1 && (v & CON1_START)) {
		CHECK(powered && gated_on && !int_status);
		starts++;
		if (!stuck && starts <= answers)
			int_status = 1;
	}
}

static bool reading(int *t)
{
	starts = 0;
	bool ok = pmic_battery_temp(t);
	CHECK(!powered && !gated_on && !con2);
	return ok;
}

int main(void)
{
	int t = 0;
	answers = 100;
	int_status = 1;
	CHECK(reading(&t) && t == 200 && starts == BATT_THERM_SAMPLES + 1);

	lose_con2 = 3;
	CHECK(reading(&t) && t == 200 && !lose_con2);
	lose_con2 = 1000000;
	CHECK(!reading(&t) && !starts);
	lose_con2 = 0;

	answers = 4;
	CHECK(!reading(&t) && starts == 5);
	stuck = true;
	CHECK(!reading(&t) && starts == 1);
	stuck = false;
	answers = 100;
	CHECK(reading(&t) && t == 200);
	if (failures)
		printf("exynos_adc_test: %d failures\n", failures);
	return failures != 0;
}
