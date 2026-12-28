#include "asteroid.h"
#include "board/board.h"
#include "lib/bytes.h"
#include "sensors/hr.h"
#include "sensors/hub.h"
#include "sensors/pah8011.h"

#define BUS       (board->light_pins.i2c)
#define ADDR      (board->hr_pins.addr)
#define IRQ       (board->hr_pins.irq)
#define TOUCH_PIN (board->hr_pins.touch)
#define TOUCH_MPM (board->hr_pins.touch_mpm)
/* Shared with the LTR-308, which sets this rate. */
#define BUS_HZ 400000

#define BANK       0x7f
#define ID         0x00
#define CH_A       0x21
#define CH_B       0x23
#define UPDATE     0x24
#define CH_C       0x25
#define TG         0x30
#define INT_MODE   0x36
#define INT_MASK   0x37
#define RPT_LO     0x56
#define RPT_HI     0x57
#define FIFO_MODE  0x5a
#define FIFO_CLEAR 0x70
#define TOUCH_DATA 0x00
#define INT_REQ    0x1b
#define CHECKSUM   0x1c
#define FIFO_COUNT 0x25
/* Each read goes on where the last ended. */
#define FIFO       0x00
#define POWER_DOWN 0x69

#define INT_FIFO   BIT(0)
#define INT_OVER   BIT(2)
#define INT_UNDER  BIT(3)
#define MASK_FIFO  BIT(0)
#define MASK_TOUCH BIT(1)
#define MASK_OVER  BIT(2)
#define MASK_UNDER BIT(3)
#define MASK_ALL   BIT(4)
#define TOUCH_INT1 BIT(0)
#define TOUCH_INT2 BIT(1)
#define TOUCHED    BIT(0)
#define TOUCH_BIT  BIT(0)

#define BATCH    30
#define WORDS    (2 * BATCH)
#define POLL_MS  500
#define PD_MS    2
#define CLEAR_MS 60
#define FRAME_MS 50
#define OUT_MS   (1000 / HR_HZ)
/* The touch flag drops only after several 8 Hz reports without skin. */
#define SETTLE_MS 1000
#define RETRY_MS  5000

_Static_assert(WORDS * 4 <= 255, "a batch in one read");

static const uint8_t init_table[][2] = {
	{ BANK, 0x00 }, { 0x14, 0x1b }, { 0x15, 0x06 }, { 0x16, 0xa0 }, { 0x17, 0x00 },
	{ 0x19, 0x2e }, { 0x1d, 0x08 }, { 0x26, 0x00 }, { 0x27, 0x0c }, { 0x28, 0x00 },
	{ 0x29, 0x04 }, { 0x33, 0x1b }, { 0x34, 0x06 }, { 0x35, 0xa0 }, { 0x36, 0x00 },
	{ 0x38, 0x2e }, { 0x3c, 0x08 }, { 0x45, 0x00 }, { 0x46, 0x0c }, { 0x47, 0x00 },
	{ 0x48, 0x04 }, { 0x52, 0x1b }, { 0x53, 0x06 }, { 0x54, 0xa0 }, { 0x55, 0x00 },
	{ 0x57, 0x2e }, { 0x5b, 0x08 }, { 0x64, 0x00 }, { 0x65, 0x0c }, { 0x66, 0x00 },
	{ 0x67, 0x04 }, { 0x70, 0x01 }, { 0x71, 0x02 }, { 0x72, 0x04 }, { 0x73, 0x0f },
	{ 0x74, 0x0c }, { 0x75, 0x03 }, { 0x2a, 0x3f }, { 0x49, 0x3f }, { 0x68, 0x3f },
	{ BANK, 0x04 }, { 0x07, 0x00 }, { 0x08, 0x00 }, { 0x0b, 0x01 }, { 0x0c, 0x01 },
	{ 0x0f, 0x00 }, { 0x10, 0x00 }, { 0x15, 0x69 }, { 0x2b, 0xfe }, { 0x34, 0x01 },
	{ BANK, 0x05 }, { 0x04, 0x06 }, { 0x5c, 0x08 }, { 0x5d, 0x08 }, { 0x5e, 0x00 },
	{ 0x60, 0x35 }, { 0x64, 0x14 }, { BANK, 0x01 }, { 0x00, 0x03 }, { 0x0b, 0x00 },
	{ 0x0e, 0x10 }, { 0x14, 0x03 }, { 0x1b, 0x01 }, { 0x38, 0x01 }, { 0x39, 0x06 },
	{ 0x40, 0x01 }, { 0x41, 0x06 }, { 0x48, 0x01 }, { 0x49, 0x06 }, { 0x59, 0x81 },
	{ 0x21, 0x68 }, { 0x23, 0x69 }, { 0x25, 0x69 }, { 0x74, 0x01 }, { 0x75, 0x03 },
};

static const uint8_t touch_table[][2] = {
	{ BANK, 0x05 }, { 0x44, 0x1f }, { BANK, 0x01 }, { 0x0b, 0x04 }, { 0x04, 0x00 },
	{ 0x05, 0x0a }, { 0x07, 0x00 }, { 0x08, 0x05 }, { 0x1c, 0x04 }, { 0x1d, 0x04 },
	{ 0x26, 0xa0 }, { 0x27, 0x0f }, { 0x12, 0x01 }, { 0x3c, 0x80 }, { 0x3d, 0x02 },
	{ 0x44, 0x80 }, { 0x45, 0x02 }, { 0x4c, 0x80 }, { 0x4d, 0x02 },
};

static const uint8_t ppg_table[][2] = {
	{ BANK, 0x05 }, { 0x44, 0x1f }, { BANK, 0x01 }, { 0x1c, 0x04 }, { 0x1d, 0x04 },
	{ 0x26, 0x40 }, { 0x27, 0x06 }, { 0x12, 0x14 }, { 0x3c, 0x80 }, { 0x3d, 0x02 },
	{ 0x44, 0x80 }, { 0x45, 0x02 }, { 0x4c, 0x80 }, { 0x4d, 0x02 },
};

static bool present, wanted, wear_wanted, on, ppg, touch, touch_read, fifo_touch, based;
static volatile bool pending;
static int worn = -1;
static uint32_t start_t, wear_changes;
static uint8_t bank = 0xff, chip_id[2];
static uint8_t fifo[WORDS * 4];
static uint32_t raw_b, raw_c, base, poll_t, batch_t, batch_ms;
static uint32_t batches, bad_sums, overflows, errors, irqs, reading_count;
static uint32_t rate = HUB_NONE;
static uint8_t quality;
static int32_t prev;
static uint32_t out_at;

static int wr(uint8_t reg, uint8_t v)
{
	uint8_t b[2] = { reg, v };
	int ret = i2c_xfer(BUS.bus, ADDR, b, 2, NULL, 0);
	errors += ret != 0;
	if (reg == BANK)
		bank = ret ? 0xff : v;
	return ret;
}

static int rd(uint8_t reg, uint8_t *v, unsigned n)
{
	int ret = i2c_xfer(BUS.bus, ADDR, &reg, 1, v, n);
	errors += ret != 0;
	return ret;
}

static int to_bank(uint8_t b)
{
	return bank == b ? 0 : wr(BANK, b);
}

static int set_bits(uint8_t b, uint8_t reg, uint8_t set, uint8_t clear)
{
	uint8_t v;
	int ret = to_bank(b) || rd(reg, &v, 1);
	return ret ? ret : wr(reg, (uint8_t)((v & ~clear) | set));
}

static int load(const uint8_t (*t)[2], unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		if (wr(t[i][0], t[i][1]))
			return -EIO;
	return 0;
}

static int update(void)
{
	return to_bank(1) || wr(UPDATE, 1);
}

static int probe(void)
{
	int ret = to_bank(0);
	if (!ret)
		ret = rd(ID, chip_id, 2);
	return ret ? ret : chip_id[0] == 0x11 && chip_id[1] == 0x80 ? 0 : -ENODEV;
}

/* Leaving power-down resets the chip's controller, the bank with it. */
static int power(bool up)
{
	int ret = to_bank(4) || wr(POWER_DOWN, !up);
	bank = 0xff;
	if (up)
		delay_ms(PD_MS);
	return ret;
}

static int clear_fifo(void)
{
	uint8_t req = 0;
	int ret = to_bank(1) || wr(FIFO_CLEAR, 1) || wr(UPDATE, 1);
	delay_ms(CLEAR_MS);
	return ret || wr(FIFO_CLEAR, 0) || wr(UPDATE, 1) || to_bank(2) || rd(INT_REQ, &req, 1) ||
	       (req && wr(INT_REQ, req));
}

static void line_up(unsigned pin)
{
	irqs++;
	pending = true;
	gpio_irq_ack(pin);
}

void pah8011_init(void)
{
	if (!ADDR)
		return;
	int ret = i2c_init(BUS.bus, BUS.sda, BUS.scl, BUS.func, BUS_HZ);
	/* PixArt's driver wakes it to ask again. */
	if (!ret && probe()) {
		power(true);
		ret = probe();
	}
	present = !ret;
	if (!present) {
		log_printf("hr: no PAH8011 (%d, id %02x%02x)\n", ret, chip_id[1], chip_id[0]);
		return;
	}
	power(false);
	gpio_config(IRQ, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_irq_config(IRQ, GPIO_IRQ_EDGE_RISING, line_up);
	if (TOUCH_PIN) {
		gpio_config(TOUCH_PIN, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
		gpio_irq_config(TOUCH_PIN, GPIO_IRQ_EDGE_BOTH, line_up);
	}
	log_printf("hr: PAH8011, powered down\n");
}

bool pah8011_is_present(void)
{
	return present;
}

/* The count is of both channels' samples, plus one. */
static int report_num(void)
{
	return to_bank(1) || wr(RPT_HI, (WORDS + 1) >> 8 & 1) || wr(RPT_LO, (WORDS + 1) & 0xff) ||
	       wr(UPDATE, 1);
}

static int start_tg(void)
{
	delay_ms(1);
	if (set_bits(1, INT_MASK, 0, MASK_FIFO | MASK_OVER | MASK_UNDER) || wr(TG, 1))
		return -EIO;
	delay_ms(1);
	return to_bank(2) || wr(INT_REQ, 0xff) || set_bits(1, INT_MASK, 0, MASK_ALL);
}

static bool start(void)
{
	uint8_t mode = 0;
	bool int2 = TOUCH_PIN != 0;
	bool ok = !power(true) && !probe() && !load(init_table, ARRAY_SIZE(init_table)) &&
		  !set_bits(1, CH_A, 0, 1) && !set_bits(1, CH_B, 0, 1) &&
		  !set_bits(1, CH_C, 0, 1) &&
		  !set_bits(1, INT_MODE, int2 ? TOUCH_INT2 : TOUCH_INT1,
			    int2 ? TOUCH_INT1 : TOUCH_INT2) &&
		  !set_bits(1, INT_MASK, int2 ? MASK_TOUCH : 0, int2 ? 0 : MASK_TOUCH) &&
		  !rd(FIFO_MODE, &mode, 1) && !update() && !report_num() &&
		  !load(touch_table, ARRAY_SIZE(touch_table)) && !update() && !start_tg();
	fifo_touch = mode & TOUCH_BIT;
	ppg = false;
	worn = -1;
	return ok;
}

static void hr_begin(void)
{
	touch = touch_read = based = false;
	rate = HUB_NONE;
	quality = 0;
	reading_count = 0;
	hr_reset();
}

static void to_ppg(void)
{
	ppg = !load(ppg_table, ARRAY_SIZE(ppg_table)) && !update() && !set_bits(1, CH_B, 1, 0) &&
	      !set_bits(1, CH_C, 1, 0) && !update();
	batch_t = time_ms();
	based = false;
	log_printf("hr: skin, %s\n", ppg ? "sampling" : "sampling failed");
}

static void to_touch(void)
{
	if (!set_bits(1, CH_B, 0, 1) && !set_bits(1, CH_C, 0, 1) && !clear_fifo() &&
	    !load(touch_table, ARRAY_SIZE(touch_table)))
		update();
	ppg = based = false;
	rate = HUB_NONE;
	hr_reset();
}

/* The touch line may float while powered down. */
static void lines(void)
{
	gpio_irq_ack(IRQ);
	gpio_irq_set_enabled(IRQ, on && wanted);
	if (!TOUCH_PIN)
		return;
	gpio_config(TOUCH_PIN, 0, GPIO_INPUT, on ? GPIO_PULL_NONE : GPIO_PULL_DOWN, 2);
	gpio_irq_ack(TOUCH_PIN);
	gpio_irq_set_enabled(TOUCH_PIN, on);
	wake_pin_set(TOUCH_MPM, !on || !wear_wanted ? WAKE_PIN_OFF :
				worn == 1           ? WAKE_PIN_LOW :
						      WAKE_PIN_HIGH);
}

static void run(void)
{
	bool need = wanted || wear_wanted;
	if (need && !on) {
		on = start();
		start_t = time_ms();
		if (!on)
			power(false);
		log_printf("hr: PAH8011 %s\n", on ? "on" : "start failed");
	} else if (!need && on) {
		if (ppg && !set_bits(1, CH_B, 0, 1) && !set_bits(1, CH_C, 0, 1))
			clear_fifo();
		power(false);
		on = ppg = false;
		worn = -1;
		log_printf("hr: PAH8011 off\n");
	} else if (on && !wanted && ppg) {
		to_touch();
	}
	lines();
}

void pah8011_set_enabled(bool enabled)
{
	if (!present || enabled == wanted)
		return;
	wanted = enabled;
	if (enabled) {
		hr_begin();
		pending = true;
		poll_t = time_ms() - POLL_MS;
	} else {
		rate = HUB_NONE;
		log_printf("hr: off, %lu batches %lu bad checksums %lu overflows %lu errors\n",
			   batches, bad_sums, overflows, errors);
	}
	run();
}

static void frame(int32_t x)
{
	bool fresh = false;
	while (out_at <= FRAME_MS) {
		fresh |= hr_add(prev + (x - prev) * (int32_t)out_at / FRAME_MS);
		out_at += OUT_MS;
	}
	out_at -= FRAME_MS;
	prev = x;
	if (fresh) {
		rate = hr_get_bpm(&quality);
		reading_count++;
	}
}

static void sample(uint32_t v)
{
	int32_t x = (int32_t)(v - base);
	if (!based || x >= HR_CLIP / 2 || x <= -HR_CLIP / 2) {
		base = v;
		x = 0;
		prev = 0;
		out_at = 0;
		based = true;
		hr_reset();
	}
	frame(x);
}

/* True when the batch carried the touch bit. */
static bool batch(void)
{
	uint8_t c[2], s[4];
	if (to_bank(2) || rd(FIFO_COUNT, c, 2) || (c[0] | c[1] << 8) < WORDS || to_bank(3) ||
	    rd(FIFO, fifo, sizeof fifo) || to_bank(2) || rd(CHECKSUM, s, 4))
		return false;
	uint32_t sum = 0;
	for (unsigned i = 0; i < WORDS; i++)
		sum ^= le32(fifo + 4 * i);
	if (sum != le32(s)) {
		bad_sums++;
		based = false;
		return false;
	}
	uint32_t now = time_ms();
	batch_ms = now - batch_t;
	batch_t = now;
	batches++;
	for (unsigned i = 0; i < BATCH; i++)
		sample((le32(fifo + 8 * i) & ~TOUCH_BIT) + (le32(fifo + 8 * i + 4) & ~TOUCH_BIT));
	raw_b = le32(fifo + 4 * (WORDS - 2));
	raw_c = le32(fifo + 4 * (WORDS - 1));
	if (fifo_touch)
		touch = raw_c & TOUCH_BIT;
	return fifo_touch;
}

static void service(void)
{
	uint8_t req, t;
	if (to_bank(2) || rd(INT_REQ, &req, 1)) {
		touch_read = false;
		return;
	}
	if (req & (INT_OVER | INT_UNDER)) {
		overflows++;
		clear_fifo();
		based = false;
		return;
	}
	bool got = (req & INT_FIFO) && ppg && batch();
	if (!got && !to_bank(2) && !rd(TOUCH_DATA, &t, 1)) {
		touch = t & TOUCHED;
		got = true;
	}
	touch_read = got;
	if (req && !to_bank(2))
		wr(INT_REQ, req);
	if (touch_read && touch && !ppg) {
		to_ppg();
	} else if (touch_read && !touch && ppg) {
		to_touch();
		log_printf("hr: no skin\n");
	}
}

void pah8011_poll(void)
{
	uint32_t now = time_ms();
	if (!on || !wanted || (!pending && now - poll_t < POLL_MS))
		return;
	pending = false;
	poll_t = now;
	service();
}

bool pah8011_can_power_collapse(void)
{
	return !on || !wanted;
}

uint32_t pah8011_get_rate(uint8_t *status, unsigned *readings)
{
	if (status)
		*status = quality;
	if (readings)
		*readings = on && wanted ? reading_count : 0;
	return rate;
}

int pah8011_get_contact(void)
{
	return on && wanted && touch_read ? touch : -1;
}

void pah8011_status(say_fn say)
{
	if (!ADDR)
		return;
	char bpm[16] = "no heart rate";
	if (rate != HUB_NONE)
		snprintf(bpm, sizeof bpm, "%lu bpm", rate);
	say("hr: PAH8011 %s, %s, %lu batches %lu ms apart, %lu bad checksums %lu overflows %lu errors %lu irqs, B %08lx C %08lx, %s\n",
	    !present ? "absent" :
	    !wanted  ? "off" :
	    !on      ? "start failed" :
	    ppg      ? "sampling" :
		       "touch only",
	    !touch_read ? "skin unknown" :
	    touch       ? "skin" :
			  "no skin",
	    batches, batch_ms, bad_sums, overflows, errors, irqs, raw_b, raw_c, bpm);
}

static bool skin_init(void)
{
	return TOUCH_PIN && present;
}

static void skin_poll(void)
{
	uint32_t now = time_ms();
	if (!wear_wanted)
		return;
	if (!on) {
		if (now - start_t >= RETRY_MS)
			run();
		return;
	}
	if (now - start_t < SETTLE_MS)
		return;
	int w = gpio_get(TOUCH_PIN) != 0;
	if (w == worn)
		return;
	worn = w;
	wear_changes++;
	wake_pin_set(TOUCH_MPM, w ? WAKE_PIN_LOW : WAKE_PIN_HIGH);
	log_printf("wear: PAH8011 %s\n", w ? "skin" : "no skin");
}

static void skin_set_enabled(bool enabled)
{
	if (enabled == wear_wanted)
		return;
	wear_wanted = enabled;
	worn = -1;
	run();
}

static int skin_on_wrist(void)
{
	return on && wear_wanted ? worn : -1;
}

static uint32_t skin_next_ms(void)
{
	if (!wear_wanted || (on && worn >= 0))
		return UINT32_MAX;
	return ms_left(start_t, on ? SETTLE_MS : RETRY_MS, time_ms());
}

static void skin_status(say_fn say)
{
	say("wear: PAH8011 touch %s, line %u, worn %d, %lu changes\n",
	    !wear_wanted ? "off" :
	    !on          ? "start failed" :
			   "on",
	    gpio_get(TOUCH_PIN), skin_on_wrist(), wear_changes);
}

const struct wear_driver wear_pah8011 = {
	.init = skin_init,
	.poll = skin_poll,
	.set_enabled = skin_set_enabled,
	.get_on_wrist = skin_on_wrist,
	.get_next_ms = skin_next_ms,
	.status = skin_status,
};
