/* What the GATT services share. */
#ifndef GATT_H
#define GATT_H
#include <stdbool.h>
#include <stdint.h>
#include "host/ble_hs.h"

#define ASTEROID_UUID(n)                                                                          \
	BLE_UUID128_INIT(0x05, 0x1d, 0x40, 0x7e, 0xa5, 0, 0, 0, 0, 0, 0, 0, (n) & 0xff, (n) >> 8, \
			 0, 0)
#define UUID128(n) (&((const ble_uuid128_t)ASTEROID_UUID(n)).u)

#define AUTH_WRITE (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN)
#define AUTH_READ  (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN)
/* Not readable: the read flags only have NimBLE ask the same security of
 * the subscription. */
#define AUTH_NOTIFY (BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN)

bool bt_gatt_is_link_secure(uint16_t conn);
/* Returns a BLE_HS_* code. */
int bt_gatt_notify(uint16_t handle, const void *data, unsigned len);
#endif
