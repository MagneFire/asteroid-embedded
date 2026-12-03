/* The MP2661 register codes and the vendor's charging rules. */
#include <stdio.h>
#include "soc/mp2661.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

int main(void)
{
	/* 15 mV steps from 3.6 V in bits 7:2; 4.395 V lands on one. */
	CHECK(mp2661_vreg(3600) == 0);
	CHECK(mp2661_vreg(4395) == 53 << 2);
	CHECK(mp2661_vreg(4200) == 40 << 2);
	CHECK(mp2661_vreg(3000) == 0);
	CHECK(mp2661_vreg(5000) == 63 << 2);
	/* 17 mA steps from 8 mA; the vendor's band currents land on them. */
	CHECK(mp2661_ichg(450) == 26 && mp2661_ichg_ma(26) == 450);
	CHECK(mp2661_ichg_ma(mp2661_ichg(42)) == 42);
	CHECK(mp2661_ichg_ma(mp2661_ichg(127)) == 127);
	CHECK(mp2661_ichg_ma(mp2661_ichg(161)) == 161);
	CHECK(mp2661_ichg_ma(mp2661_ichg(280)) == 280 && mp2661_ichg_ma(mp2661_ichg(270)) == 263);
	CHECK(mp2661_ichg(1000) == 31 && mp2661_ichg(0) == 0);

	/* The fixed fields as the vendor's tree has them. */
	CHECK(MP2661_IN_VIN(4600) == 9 << 3);
	CHECK(MP2661_IN_IIN(455) == 7 && MP2661_IN_IIN(85) == 0 && MP2661_IN_IIN(355) == 6);
	CHECK(MP2661_UVLO(2500) == 1);
	CHECK(MP2661_DISCHG_MA(2400) == 11 << 3);
	CHECK(MP2661_TRICKLE_MA(6) == 0);
	CHECK(MP2661_TIMER_CC(5) == 1 << 1 && MP2661_TIMER_CC(12) == 3 << 1);
	CHECK(MP2661_MISC_THERMAL(120) == 3);
	CHECK(MP2661_STATUS_CHG(0x18) == MP2661_DONE && MP2661_STATUS_CHG(0x10) == MP2661_FAST);

	/* The bands, and 3 C to leave hot or cold. */
	CHECK(mp2661_zone(-10, MP2661_ZONE_NONE) == MP2661_COLD);
	CHECK(mp2661_zone(0, MP2661_ZONE_NONE) == MP2661_ZONE1);
	CHECK(mp2661_zone(20, MP2661_COLD) == MP2661_COLD);
	CHECK(mp2661_zone(30, MP2661_COLD) == MP2661_ZONE1);
	CHECK(mp2661_zone(100, MP2661_ZONE1) == MP2661_ZONE2);
	CHECK(mp2661_zone(150, MP2661_ZONE2) == MP2661_ZONE3);
	CHECK(mp2661_zone(199, MP2661_ZONE3) == MP2661_ZONE3);
	CHECK(mp2661_zone(200, MP2661_ZONE3) == MP2661_ZONE4);
	CHECK(mp2661_zone(449, MP2661_ZONE4) == MP2661_ZONE4);
	CHECK(mp2661_zone(450, MP2661_ZONE4) == MP2661_HOT);
	CHECK(mp2661_zone(425, MP2661_HOT) == MP2661_HOT);
	CHECK(mp2661_zone(419, MP2661_HOT) == MP2661_ZONE4);
	CHECK(mp2661_zone_ma(MP2661_COLD) == 0 && mp2661_zone_ma(MP2661_ZONE1) == 42 &&
	      mp2661_zone_ma(MP2661_ZONE2) == 127 && mp2661_zone_ma(MP2661_ZONE3) == 161 &&
	      mp2661_zone_ma(MP2661_ZONE4) == 450 && mp2661_zone_ma(MP2661_HOT) == 0);

	/* Looked at again on 1 C, or once hot or cold can be left. */
	CHECK(mp2661_zone_due(250, 0, MP2661_ZONE_NONE));
	CHECK(!mp2661_zone_due(259, 250, MP2661_ZONE4));
	CHECK(mp2661_zone_due(260, 250, MP2661_ZONE4));
	CHECK(mp2661_zone_due(240, 250, MP2661_ZONE4));
	CHECK(mp2661_zone_due(419, 425, MP2661_HOT));
	CHECK(!mp2661_zone_due(421, 425, MP2661_HOT));
	CHECK(mp2661_zone_due(30, 25, MP2661_COLD));

	/* Under 4.0 V: 4.2 V at 450 mA. */
	struct mp2661_step s = { 0 };
	struct mp2661_target t = { 4395, 42, false };
	mp2661_step(&s, 3900, 400, false, &t);
	CHECK(t.float_mv == 4200 && t.ichg_ma == 450 && !t.restart);
	/* Between 4.0 V and 4.2 V the step needs 3 looks at 280 mA or less,
	 * the last over 4.1 V. */
	mp2661_step(&s, 4150, 300, false, &t);
	mp2661_step(&s, 4150, 280, false, &t);
	mp2661_step(&s, 4150, 200, false, &t);
	CHECK(t.float_mv == 4200 && !s.stepped);
	mp2661_step(&s, 4150, 200, false, &t);
	CHECK(t.float_mv == 4395 && t.ichg_ma == 280 && s.stepped && !t.restart);
	mp2661_step(&s, 4180, 100, false, &t);
	CHECK(t.float_mv == 4395 && t.ichg_ma == 280);
	/* Under 4.1 V the third look does not step. */
	s = (struct mp2661_step){ 0 };
	for (int i = 0; i < 3; i++)
		mp2661_step(&s, 4050, 100, false, &t);
	CHECK(t.float_mv == 4200 && !s.stepped && s.count == 0);
	/* A charge the chip ended under 4.2 V steps at once and restarts. */
	mp2661_step(&s, 4190, 0, true, &t);
	CHECK(t.float_mv == 4395 && t.ichg_ma == 280 && t.restart && s.stepped);
	/* Over 4.2 V: 4.395 V, restarted once, 263 mA once the current is low. */
	s = (struct mp2661_step){ 0 };
	mp2661_step(&s, 4250, 200, false, &t);
	CHECK(t.float_mv == 4395 && t.ichg_ma == 280 && t.restart);
	mp2661_step(&s, 4300, 93, false, &t);
	CHECK(t.ichg_ma == 263 && !t.restart);
	/* Back under 4.2 V and up again restarts again. */
	mp2661_step(&s, 4190, 300, false, &t);
	mp2661_step(&s, 4250, 300, false, &t);
	CHECK(t.restart);

	CHECK(mp2661_full(4350, 96));
	CHECK(!mp2661_full(4349, 100));
	CHECK(!mp2661_full(4390, 95));

	puts(failures ? "mp2661_test: FAILED" : "mp2661_test: ok");
	return failures != 0;
}
