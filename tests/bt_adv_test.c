/* The advertising tiers. */
#include <stdio.h>
#include "bt/bt.h"
#include "check.h"

static bool is(struct bt_adv a, enum bt_adv_tier tier, unsigned min_ms, unsigned max_ms,
	       uint32_t duration_ms)
{
	return a.tier == tier && a.itvl_min == BT_ADV_MS(min_ms) &&
	       a.itvl_max == BT_ADV_MS(max_ms) && a.duration_ms == duration_ms;
}

/* Asleep and worn it is slow, off the wrist slower. */
static void asleep(void)
{
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ 0 }), BT_ADV_SLOW, 1000, 1040, 0));
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ .low_power = true }), BT_ADV_IDLE, 2000,
		 2100, 0));
}

/* A fast window asleep runs for what is left of it, so the host steps
 * down when it ends. */
static void window(void)
{
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ .fast_left_ms = BT_ADV_FAST_SYNC_MS }),
		 BT_ADV_FAST, 100, 150, BT_ADV_FAST_SYNC_MS));
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ .fast_left_ms = 1 }), BT_ADV_FAST, 100,
		 150, 1));
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ .low_power = true,
							   .fast_left_ms = BT_ADV_FAST_LOST_MS }),
		 BT_ADV_IDLE, 2000, 2100, 0));
}

/* Awake it is fast until something changes, off the wrist too. */
static void awake(void)
{
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ .awake = true }), BT_ADV_FAST, 100, 150,
		 0));
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ .awake = true, .fast_left_ms = 5000 }),
		 BT_ADV_FAST, 100, 150, 0));
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){ .awake = true, .low_power = true }),
		 BT_ADV_FAST, 100, 150, 0));
}

/* A fixed interval holds in every state. */
static void fixed(void)
{
	uint16_t lo = BT_ADV_MS(1280), hi = BT_ADV_MS(1280);
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){
			 .awake = true, .fixed_min = lo, .fixed_max = hi }),
		 BT_ADV_FIXED, 1280, 1280, 0));
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){
			 .low_power = true, .fixed_min = lo, .fixed_max = hi }),
		 BT_ADV_FIXED, 1280, 1280, 0));
	CHECK(is(bt_adv_pick(&(const struct bt_adv_input){
			 .fast_left_ms = 5000, .fixed_min = lo, .fixed_max = hi }),
		 BT_ADV_FIXED, 1280, 1280, 0));
}

int main(void)
{
	asleep();
	window();
	awake();
	fixed();
	if (failures)
		return 1;
	puts("bt_adv_test: ok");
	return 0;
}
