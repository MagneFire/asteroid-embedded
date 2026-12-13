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
	CHECK(is(bt_adv_pick(false, false, 0, 0, 0), BT_ADV_SLOW, 1000, 1040, 0));
	CHECK(is(bt_adv_pick(false, true, 0, 0, 0), BT_ADV_IDLE, 2000, 2100, 0));
}

/* A fast window asleep runs for what is left of it, so the host steps
 * down when it ends. */
static void window(void)
{
	CHECK(is(bt_adv_pick(false, false, BT_ADV_FAST_SYNC_MS, 0, 0), BT_ADV_FAST, 100, 150,
		 BT_ADV_FAST_SYNC_MS));
	CHECK(is(bt_adv_pick(false, false, 1, 0, 0), BT_ADV_FAST, 100, 150, 1));
	CHECK(is(bt_adv_pick(false, true, BT_ADV_FAST_LOST_MS, 0, 0), BT_ADV_IDLE, 2000, 2100, 0));
}

/* Awake it is fast until something changes, off the wrist too. */
static void awake(void)
{
	CHECK(is(bt_adv_pick(true, false, 0, 0, 0), BT_ADV_FAST, 100, 150, 0));
	CHECK(is(bt_adv_pick(true, false, 5000, 0, 0), BT_ADV_FAST, 100, 150, 0));
	CHECK(is(bt_adv_pick(true, true, 0, 0, 0), BT_ADV_FAST, 100, 150, 0));
}

/* A fixed interval holds in every state. */
static void fixed(void)
{
	uint16_t lo = BT_ADV_MS(1280), hi = BT_ADV_MS(1280);
	CHECK(is(bt_adv_pick(true, false, 0, lo, hi), BT_ADV_FIXED, 1280, 1280, 0));
	CHECK(is(bt_adv_pick(false, true, 0, lo, hi), BT_ADV_FIXED, 1280, 1280, 0));
	CHECK(is(bt_adv_pick(false, false, 5000, lo, hi), BT_ADV_FIXED, 1280, 1280, 0));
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
