/* The M4 sensor hub's I2C protocols, no hardware involved. In normal
 * running a register is a bank and an offset, little endian data after
 * them. The ROM bootloader takes opcodes with their inverse, then a big
 * endian address with an XOR of its bytes, and answers ACK, NACK or BUSY
 * to each. A hub that has crashed answers every register read with
 * zeros, and the panic probe with a magic word. */
#ifndef M4_PROTO_H
#define M4_PROTO_H
#include <stdbool.h>
#include <stdint.h>

#define M4_BL_ACK     0x79
#define M4_BL_NACK    0x1f
#define M4_BL_BUSY    0x76
#define M4_BL_READ    0x11
#define M4_BL_GO      0x21
#define M4_FLASH_BASE 0x08000000u
#define M4_MARK_MAX   8

/* What differs between the hub of the 2015 watch and that of the 2014
 * one, an older firmware on a smaller chip: where the firmware starts
 * and what marks a complete one at the end of the flash, the numbers of
 * the register banks, and the interrupts, one 32-bit wake enable and
 * status against three bytes of each. The older hub's reset line has to
 * be driven high, it keeps the wall clock, is told whether the screen
 * is on and has the light sensor. */
struct m4_variant {
	uint32_t start, mark_addr;
	uint8_t mark[M4_MARK_MAX], mark_size;
	uint8_t general, pedometer, mets, power, gesture;
	uint8_t settings, light; /* 0 for a hub without */
	uint8_t profile;         /* the user settings bank, as settings without the screen */
	/* The heart rate bank and where its rate in bpm and its confidence are. */
	uint8_t heart, heart_bpm, heart_confidence;
	/* The passive bank: what the hub logs by itself every five minutes. */
	uint8_t passive;
	uint8_t accel_x, version_size;
	bool byte_irqs, drives_reset, keeps_time;
};
extern const struct m4_variant m4_smelt, m4_minnow;

#define M4_BANK_ACCEL            0
#define M4_BANK_PANIC            0xff
#define M4_GENERAL_UTC           0x00
#define M4_GENERAL_VERSION       0x0a
#define M4_GENERAL_NOWAKE_ENABLE 0x0c
#define M4_GENERAL_WAKE_ENABLE   0x10
#define M4_GENERAL_NOWAKE_STATUS 0x14
#define M4_GENERAL_WAKE_STATUS   0x18
/* The older hub's three enable bytes and three status bytes. */
#define M4_GENERAL_INT_ENABLE 0x0b
#define M4_GENERAL_INT_STATUS 0x0e
#define M4_SETTINGS_SCREEN    0x00
#define M4_SCREEN_OFF         0
#define M4_SCREEN_ON          1
#define M4_LIGHT_RATE         0x02
#define M4_LIGHT_VALUE        0x04
#define M4_PEDOMETER_ENABLE   0x00
/* Activity, equipment type, the step count, then the distances: read as
 * one block, so the hub never sees a request for the count itself (see
 * m4_steps). */
#define M4_PEDOMETER_BLOCK      0x02
#define M4_PEDOMETER_BLOCK_SIZE 18
#define M4_PEDOMETER_STEPS      0x04
#define M4_PEDOMETER_DISTANCE   0x10
#define M4_METS_ENABLE          0x00
#define M4_METS_CALORIES        0x14
/* Age, gender (1 male), height in cm, weight in kg: one byte each, as the
 * vendor writes them. */
#define M4_PROFILE_AGE 0x01
/* The time between heart rate samples in ms, -1 for off. */
#define M4_HEART_RATE_MS 0x04
/* Passive logging on (1) or off, then a ring of M4_PASSIVE_SLOTS: each
 * slot's time (UTC, 0 for empty), heart rate and its confidence, read
 * as the vendor reads them. */
#define M4_PASSIVE_ENABLE      0x00
#define M4_PASSIVE_TIME        0x04
#define M4_PASSIVE_HEART       0x64
#define M4_PASSIVE_CONFIDENCE  0x7c
#define M4_PASSIVE_SLOTS       12
#define M4_POWER_ENABLE        0x01
#define M4_POWER_STILL_TIMEOUT 0x02
#define M4_POWER_STATE         0x08
#define M4_GESTURE_FIRST       0x01
#define M4_ACCEL_RATE          0x02
#define M4_PANIC_PROBE         0xcd
#define M4_PANIC_MAGIC         0xdeadbeefu

/* Wake interrupt bits: the hub raises its wake line for the ones
 * enabled. These are the newer hub's; the older one's bytes are turned
 * into them, with anything else it reports as M4_WAKE_OTHER. */
#define M4_WAKE_STILL   (1u << 0)
#define M4_WAKE_MOTION  (1u << 1)
#define M4_WAKE_GESTURE (1u << 2)
#define M4_WAKE_PASSIVE (1u << 3)
#define M4_WAKE_OTHER   (1u << 31)
/* The vendor's still mode timeout, in seconds. */
#define M4_STILL_TIMEOUT_S 600

void m4_bl_address(uint32_t addr, uint8_t out[5]);
bool m4_barker_ok(const struct m4_variant *variant, const uint8_t *data);
uint32_t m4_u32(const uint8_t *data);
void m4_put_u16(uint16_t value, uint8_t *out);
void m4_put_u32(uint32_t value, uint8_t *out);
/* A wrist turn or a look at the watch, from the wake status and the
 * first gesture and its value: looking away is a gesture too. */
bool m4_is_tilt(uint32_t wake_status, uint8_t gesture, int8_t value);
/* The wake interrupts to enable: the hub's still and motion states
 * always, so they can be followed, the gesture and the passive ring
 * getting full only when wanted. */
uint32_t m4_wake_mask(bool tilt, bool passive);
/* The same for the hub's own registers, and what it reports back from
 * them as the bits above. The older hub's three bytes count from the
 * first up. */
uint32_t m4_irq_enable(const struct m4_variant *variant, bool tilt, bool passive);
uint32_t m4_irq_wake(const struct m4_variant *variant, uint32_t status);
/* The step count and the distance out of the pedometer block read from
 * M4_PEDOMETER_BLOCK. */
uint32_t m4_block_steps(const uint8_t *block);
uint32_t m4_block_distance(const uint8_t *block);

/* The passive ring's readings newer than `after` (UTC), with a rate,
 * oldest first. */
struct m4_passive_reading {
	uint32_t time_s;
	uint8_t bpm;
};

unsigned m4_passive_readings(const uint8_t *times, const uint8_t *heart, const uint8_t *confidence,
			     uint32_t after, struct m4_passive_reading *out);

/* A register read: the bank, its offset and the bytes wanted. */
typedef int (*m4_read_fn)(void *ctx, uint8_t bank, uint8_t offset, uint8_t *data, unsigned len);
/* The most one transfer reads: the smallest controller FIFO, smelt's. */
#define M4_READ_MAX 32
/* A read of any length, in transfers of at most M4_READ_MAX, each from
 * where the last one ended. */
int m4_read(m4_read_fn read, void *ctx, uint8_t bank, uint8_t offset, uint8_t *data, unsigned len);
/* The passive ring is read every five minutes, or sooner when the hub
 * says it is full. A failed read waits for the next five minutes: the
 * hub wipes the ring the boundary after it says so, and a read that
 * keeps failing must not keep the bus busy until then. */
#define M4_PASSIVE_MS (5 * 60 * 1000)

struct m4_passive {
	bool due;
	uint32_t read_ms, after;
};

/* The ring's new readings into out, oldest first; 0 when it is not
 * time yet, -1 when the read failed. */
int m4_passive_read(struct m4_passive *passive, uint32_t now, m4_read_fn read, void *ctx,
		    uint8_t bank, struct m4_passive_reading *out);
/* The answer to the panic probe says the hub has crashed. */
bool m4_panicked(const uint8_t *reply);
#endif
