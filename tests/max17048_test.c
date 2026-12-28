#include <stdio.h>
#include "check.h"
#include "soc/max17048.h"

static const struct max17048_cell cell = { 71, 98, -8, 1000, 50, -1600, -9200 };

int main(void)
{
	CHECK(max17048_calc_mv(0xc0c0) == 3855);
	CHECK(max17048_calc_soc01(0x768c) == 592);

	CHECK(max17048_calc_percent(&cell, 0, 1000) == 0);
	CHECK(max17048_calc_percent(&cell, 2, 1000) == 0);
	CHECK(max17048_calc_percent(&cell, 3, 1000) == 1);
	CHECK(max17048_calc_percent(&cell, 592, 1000) == 59);
	CHECK(max17048_calc_percent(&cell, 1000, 1000) == 100);

	CHECK(max17048_calc_full_max(&cell, 1040) == 1029);
	CHECK(max17048_calc_full_max(&cell, 900) == 940);
	CHECK(max17048_calc_full_max(&cell, 1100) == 1039);

	CHECK(max17048_calc_crate_ua(0xfffe, 300) == 624);
	CHECK(max17048_calc_crate_ua(5, 300) == -1560);
	CHECK(max17048_calc_crate_ua(0x8000, 300) == 32768 * 312);

	CHECK(max17048_calc_rcomp(&cell, false, 20) == 71);
	CHECK(max17048_calc_rcomp(&cell, true, 20) == 98);
	CHECK(max17048_calc_rcomp(&cell, true, 30) == 82);
	CHECK(max17048_calc_rcomp(&cell, false, 80) == 0);
	CHECK(max17048_calc_rcomp(&cell, false, 10) == 163);
	CHECK(max17048_calc_rcomp(&cell, true, -5) == 255);

	CHECK(max17048_is_sane(0x0012, 0x00ff, 3855));
	CHECK(max17048_is_sane(0x0011, 0x0000, 3600));
	CHECK(!max17048_is_sane(0x0012, 0x01ff, 3855));
	CHECK(!max17048_is_sane(0x0020, 0x00ff, 3855));
	CHECK(!max17048_is_sane(0x0012, 0x00ff, 2400));
	CHECK(!max17048_is_sane(0x0012, 0x00ff, 4600));

	if (failures)
		printf("max17048_test: %d failures\n", failures);
	return failures != 0;
}
