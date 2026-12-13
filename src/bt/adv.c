#include "bt.h"

#define FAST_MIN BT_ADV_MS(100)
#define FAST_MAX BT_ADV_MS(150)
/* Not a divisor of the 1280 ms a phone's background scan repeats at, so
 * the events drift through its short window instead of missing it for
 * good. */
#define SLOW_MIN BT_ADV_MS(1000)
#define SLOW_MAX BT_ADV_MS(1040)
#define IDLE_MIN BT_ADV_MS(2000)
#define IDLE_MAX BT_ADV_MS(2100)

struct bt_adv bt_adv_pick(bool awake, bool idle, uint32_t fast_left_ms, uint16_t fixed_min,
			  uint16_t fixed_max)
{
	if (fixed_max)
		return (struct bt_adv){ BT_ADV_FIXED, fixed_min, fixed_max, 0 };
	if (awake)
		return (struct bt_adv){ BT_ADV_FAST, FAST_MIN, FAST_MAX, 0 };
	if (idle)
		return (struct bt_adv){ BT_ADV_IDLE, IDLE_MIN, IDLE_MAX, 0 };
	if (fast_left_ms)
		return (struct bt_adv){ BT_ADV_FAST, FAST_MIN, FAST_MAX, fast_left_ms };
	return (struct bt_adv){ BT_ADV_SLOW, SLOW_MIN, SLOW_MAX, 0 };
}
