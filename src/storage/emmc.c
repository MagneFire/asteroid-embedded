/* eMMC: the card's side, on the SoC's host controller (emmc_host.h).
 * Every init starts from CMD0, as a bootloader may leave the card
 * deselected and asleep. Data moves through an aligned bounce buffer.
 * Writes are refused unless the whole range lies inside one range of
 * the write guard; the guard only accepts ranges inside the
 * emmc_get_write_partition partition. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "lib/bytes.h"
#include "lib/crc32.h"
#include "emmc.h"
#include "emmc_host.h"

#define EMMC_IDLE_MS  3000
#define WRITE_SLOW_MS 100
#define WRITE_BUSY_MS 10000
#define FLUSH_BUSY_MS 30000
#define READ_MS       2000
#define OFF_MS        50
#define STATUS_TRIES  4

#define OCR_REQUEST         0x40ff8000u
#define OCR_READY           BIT(31)
#define OCR_SECTOR          BIT(30)
#define RCA                 2u
#define STATUS_READY        BIT(8)
#define STATUS_STATE(s)     (((s) >> 9) & 0xf)
#define STATE_TRAN          4u
#define STATUS_CMD_ERRORS   (BIT(23) | BIT(22))
#define STATUS_SWITCH_ERROR BIT(7)
#define SWITCH_WRITE_BYTE   3u
#define SWITCH_CLEAR_BITS   2u
#define EXT_CSD_FLUSH_CACHE 32
#define EXT_CSD_CACHE_CTRL  33
#define EXT_CSD_BUS_WIDTH   183
#define EXT_CSD_HS_TIMING   185
#define EXT_CSD_PART_CONFIG 179
#define EXT_CSD_CARD_TYPE   196
#define EXT_CSD_SEC_COUNT   212

#define MAX_PARTS 64u
#define MAX_GUARD 32u

static struct emmc_info card;
static struct emmc_part parts[MAX_PARTS];
static unsigned nparts;
static struct emmc_range guard[MAX_GUARD];
static unsigned nguard;
static uint32_t guard_first, guard_count;
static struct emmc_range update;

uint8_t emmc_bounce[EMMC_XFER_BLOCKS * EMMC_BLOCK] __attribute__((aligned(64)));
static uint8_t gpt_buf[32 * EMMC_BLOCK] __attribute__((aligned(64)));

static int cmd(uint32_t index, uint32_t arg, uint32_t flags, uint32_t *resp)
{
	struct emmc_cmd c = { .index = index, .arg = arg, .flags = flags };
	int ret = emmc_host_send(&c);
	if (!ret && resp)
		*resp = c.resp[0];
	if (!ret && (flags & CMD_INDEX) && (c.resp[0] & STATUS_ERRORS)) {
		log_printf("emmc: cmd%lu arg %08lx: status %08lx\n", index, arg, c.resp[0]);
		return -EIO;
	}
	return ret;
}

/* The card reports a lost command in its next answer, which is no error then. */
static int card_status(uint32_t *st)
{
	struct emmc_cmd c = { .index = 13, .arg = RCA << 16, .flags = R1 };
	uint32_t missed = 0;
	int ret;
	for (unsigned i = 1; (ret = emmc_host_send(&c)); i++) {
		if (i == STATUS_TRIES)
			return ret;
		missed = STATUS_CMD_ERRORS;
	}
	*st = c.resp[0] & ~missed;
	if (*st & STATUS_ERRORS) {
		log_printf("emmc: cmd13: status %08lx\n", *st);
		return -EIO;
	}
	return 0;
}

/* Reading the status clears some of its bits, so *seen gets them all. */
static int wait_tran_seen(uint32_t timeout_ms, uint32_t *seen)
{
	uint32_t t0 = time_ms(), st = 0;
	*seen = 0;
	for (;;) {
		int ret = card_status(&st);
		if (ret)
			return ret;
		*seen |= st;
		if ((st & STATUS_READY) && STATUS_STATE(st) == STATE_TRAN)
			return 0;
		uint32_t gone = time_ms() - t0;
		if (gone > timeout_ms) {
			log_printf("emmc: card stuck, status %08lx\n", st);
			return -ETIMEDOUT;
		}
		wdt_feed();
		if (gone > 2)
			delay_ms(1);
	}
}

static int wait_tran(uint32_t timeout_ms)
{
	uint32_t seen;
	return wait_tran_seen(timeout_ms, &seen);
}

static int ext_csd_switch(uint32_t access, uint32_t index, uint32_t value)
{
	int ret = cmd(6, access << 24 | index << 16 | value << 8, R1B, NULL);
	if (ret)
		return ret;
	uint32_t seen;
	if ((ret = wait_tran_seen(1000, &seen)))
		return ret;
	/* Only logged, as a card that refuses one may work without it. */
	if (seen & STATUS_SWITCH_ERROR)
		log_printf("emmc: card refused ext_csd %lu = %lu\n", index, value);
	return 0;
}

static int read_ext_csd(void)
{
	struct emmc_cmd c = { .index = 8, .flags = R1, .blocks = 1, .blksz = 512, .read = true };
	int ret = emmc_host_send(&c);
	if (!ret)
		memcpy(card.ext_csd, emmc_bounce, 512);
	return ret;
}

static int card_ready(uint32_t *ocr, bool again)
{
	int ret;
	if ((ret = cmd(0, 0, R_NONE, NULL)))
		return ret;
	delay_ms(1);
	uint32_t t0 = time_ms();
	do {
		if ((ret = cmd(1, OCR_REQUEST, R3, ocr)))
			return ret;
		if (*ocr & OCR_READY) {
			if (!again)
				log_printf("emmc: ocr %08lx after %lu ms\n", *ocr, time_ms() - t0);
			return 0;
		}
		delay_ms(1);
		wdt_feed();
	} while (time_ms() - t0 < 1500);
	log_printf("emmc: card never left busy, ocr %08lx\n", *ocr);
	return -ETIMEDOUT;
}

static int card_identify(bool again)
{
	struct emmc_cmd c;
	uint32_t ocr = 0;
	emmc_host_open_drain(true);
	int ret = card_ready(&ocr, again);
	if (ret) {
		log_printf("emmc: no answer to CMD1 (%d), waking the card from sleep\n", ret);
		cmd(5, RCA << 16, R1B, NULL);
		if ((ret = card_ready(&ocr, again)))
			return ret;
	}
	card.ocr = ocr;
	card.sector_mode = ocr & OCR_SECTOR;
	c = (struct emmc_cmd){ .index = 2, .flags = R2 };
	if ((ret = emmc_host_send(&c)))
		return ret;
	memcpy(card.cid, c.resp, sizeof card.cid);
	if ((ret = cmd(3, RCA << 16, R1, NULL)))
		return ret;
	card.rca = RCA;
	emmc_host_open_drain(false);
	c = (struct emmc_cmd){ .index = 9, .arg = RCA << 16, .flags = R2 };
	if ((ret = emmc_host_send(&c)))
		return ret;
	memcpy(card.csd, c.resp, sizeof card.csd);
	if ((ret = cmd(7, RCA << 16, R1B, NULL)))
		return ret;
	return wait_tran(1000);
}

static int card_speed_up(void)
{
	int ret;
	if ((ret = ext_csd_switch(SWITCH_WRITE_BYTE, EXT_CSD_HS_TIMING, 1))) {
		log_printf("emmc: HS_TIMING switch failed %d\n", ret);
		return ret;
	}
	emmc_host_high_speed();
	if ((ret = emmc_host_clock(50000000, &card.clock_hz)))
		return ret;
	card.high_speed = true;
	if ((ret = wait_tran(1000)))
		return ret;
	unsigned width = emmc_host_get_max_width();
	if ((ret = ext_csd_switch(SWITCH_WRITE_BYTE, EXT_CSD_BUS_WIDTH, width == 8 ? 2 : 1))) {
		log_printf("emmc: BUS_WIDTH switch failed %d\n", ret);
		return ret;
	}
	emmc_host_set_width(width);
	card.bus_width = width;
	return 0;
}

static bool card_asleep, card_off, setup_fast;
static uint32_t last_io_t, power_off_t;

__attribute__((weak)) void emmc_host_power(bool on)
{
}

static int card_setup(bool fast, bool again)
{
	card.ready = card.high_speed = false;
	card.bus_width = 1;
	card_asleep = false;
	if (card_off) {
		uint32_t gone = time_ms() - power_off_t;
		if (gone < OFF_MS)
			delay_ms(OFF_MS - gone);
		emmc_host_power(true);
		card_off = false;
	}
	uint32_t t0 = time_ms();
	int ret = emmc_host_init(&card);
	if (!ret)
		ret = card_identify(again);
	if (!ret)
		ret = read_ext_csd();
	if (!ret && (card.ext_csd[EXT_CSD_PART_CONFIG] & 7)) {
		log_printf("emmc: partition access %u, switching to the user area\n",
			   card.ext_csd[EXT_CSD_PART_CONFIG] & 7);
		ret = ext_csd_switch(SWITCH_CLEAR_BITS, EXT_CSD_PART_CONFIG, 7);
	}
	if (!ret && fast)
		ret = card_speed_up();
	if (!ret)
		ret = read_ext_csd();
	if (!ret) {
		const uint8_t *e = card.ext_csd;
		card.sectors = card.sector_mode ? (uint32_t)e[EXT_CSD_SEC_COUNT] |
							  (uint32_t)e[EXT_CSD_SEC_COUNT + 1] << 8 |
							  (uint32_t)e[EXT_CSD_SEC_COUNT + 2] << 16 |
							  (uint32_t)e[EXT_CSD_SEC_COUNT + 3] << 24 :
						  0;
		/* The bus width is not looked at: an older card reads it back
		 * as 0, and this read came over the bus as it is set. */
		if ((e[EXT_CSD_PART_CONFIG] & 7) || (fast && e[EXT_CSD_HS_TIMING] != 1)) {
			log_printf("emmc: ext_csd disagrees: part %02x hs %02x\n",
				   e[EXT_CSD_PART_CONFIG], e[EXT_CSD_HS_TIMING]);
			ret = -EIO;
		}
		if (!card.sector_mode) {
			log_printf("emmc: byte-addressed card not supported\n");
			ret = -EINVAL;
		}
	}
	card.ready = !ret;
	last_io_t = time_ms();
	if (ret || !again)
		log_printf("emmc: %s %s in %lu ms: %lu sectors, %u-bit, %lu Hz\n",
			   again ? "setup again" : "init", ret ? "failed" : "done", time_ms() - t0,
			   card.sectors, card.bus_width, card.clock_hz);
	return ret;
}

static void emmc_clear_guard(void)
{
	nguard = 0;
	guard_first = guard_count = 0;
}

int emmc_init(bool fast)
{
	static uint32_t generation;
	memset(&card, 0, sizeof card);
	card.generation = ++generation;
	nparts = 0;
	emmc_clear_guard();
	emmc_update_lock();
	setup_fast = fast;
	return card_setup(fast, false);
}

static int card_resetup(void)
{
	uint32_t cid[4], sectors = card.sectors;
	memcpy(cid, card.cid, sizeof cid);
	int err = card_setup(setup_fast, true);
	if (!err && (memcmp(cid, card.cid, sizeof cid) || card.sectors != sectors)) {
		log_printf("emmc: another card answered, card disabled\n");
		card.ready = false;
		err = -ENODEV;
	}
	return err;
}

const struct emmc_info *emmc_get_card(void)
{
	return &card;
}

int emmc_flush(void)
{
	if (!card.ready || card_asleep || card_off)
		return -ENODEV;
	if (!(card.ext_csd[EXT_CSD_CACHE_CTRL] & 1))
		return 0;
	/* R1, as hosts by default wait a second at most for a busy card. */
	int ret = cmd(6, SWITCH_WRITE_BYTE << 24 | EXT_CSD_FLUSH_CACHE << 16 | 1 << 8, R1, NULL);
	uint32_t seen = 0;
	if (!ret)
		ret = wait_tran_seen(FLUSH_BUSY_MS, &seen);
	if (!ret && (seen & STATUS_SWITCH_ERROR)) {
		log_printf("emmc: card refused to flush its cache\n");
		ret = -EIO;
	}
	return ret;
}

/* The card asleep as the vendor's suspend leaves it: cache flushed,
 * deselected, CMD5 sleep, the card's clock stopped and the host's clocks
 * off. Any transfer wakes it; a card that does not wake is set up again. */
int emmc_sleep(bool on)
{
	if (!card.ready || (!card_off && on == card_asleep))
		return card.ready ? 0 : -ENODEV;
	if (card_off)
		return on ? 0 : card_resetup();
	int ret;
	if (on) {
		if ((ret = wait_tran(1000)))
			goto fail;
		if ((card.ext_csd[EXT_CSD_CACHE_CTRL] & 1) &&
		    (ret = ext_csd_switch(SWITCH_WRITE_BYTE, EXT_CSD_FLUSH_CACHE, 1)))
			goto fail;
		if ((ret = cmd(7, 0, R_NONE, NULL)))
			goto fail;
		if ((ret = cmd(5, RCA << 16 | BIT(15), R1B, NULL))) {
			if (cmd(7, RCA << 16, R1B, NULL))
				card.ready = false;
			goto fail;
		}
		emmc_host_rest(true);
		card_asleep = true;
	} else {
		card_asleep = false;
		if ((ret = emmc_host_rest(false)) || (ret = cmd(5, RCA << 16, R1B, NULL)) ||
		    (ret = cmd(7, RCA << 16, R1B, NULL)) || (ret = wait_tran(1000))) {
			log_printf("emmc: wake failed (%d), setting the card up again\n", ret);
			return card_resetup();
		}
	}
	return 0;
fail:
	log_printf("emmc: %s failed (%d)%s\n", on ? "sleep" : "wake", ret,
		   card.ready ? "" : ", card disabled");
	return ret;
}

/* A sleeping card only takes CMD0 and CMD5, so it is woken to flush its cache. */
int emmc_power_off(void)
{
	if (!card.ready || card_off || !card.power_control)
		return 0;
	int err = 0;
	if (card_asleep) {
		card_asleep = false;
		if (!(err = emmc_host_rest(false)) && !(err = cmd(5, RCA << 16, R1B, NULL)) &&
		    !(err = cmd(7, RCA << 16, R1B, NULL)))
			err = wait_tran(1000);
	}
	if (!err && (card.ext_csd[EXT_CSD_CACHE_CTRL] & 1))
		err = ext_csd_switch(SWITCH_WRITE_BYTE, EXT_CSD_FLUSH_CACHE, 1);
	emmc_host_power(false);
	card_off = true;
	power_off_t = time_ms();
	if (err)
		log_printf("emmc: off without flushing its cache (%d)\n", err);
	return err;
}

/* While the watch sleeps, once nothing has used the card for a while. */
void emmc_idle(void)
{
	if (card.ready && !card_asleep && !card_off && time_ms() - last_io_t >= EMMC_IDLE_MS &&
	    emmc_sleep(true))
		last_io_t = time_ms();
}

uint32_t emmc_get_next_ms(void)
{
	if (!card.ready || card_asleep || card_off)
		return UINT32_MAX;
	uint32_t gone = time_ms() - last_io_t;
	return gone >= EMMC_IDLE_MS ? 1 : EMMC_IDLE_MS - gone;
}

static int xfer(uint32_t lba, uint32_t n, void *buf, bool read)
{
	if (!card.ready)
		return -ENODEV;
	if ((card_asleep || card_off) && emmc_sleep(false))
		return -EIO;
	last_io_t = time_ms();
	if (!n || lba >= card.sectors || n > card.sectors - lba)
		return -EINVAL;
	uint8_t *p = buf;
	while (n) {
		uint32_t k = n < EMMC_XFER_BLOCKS ? n : EMMC_XFER_BLOCKS;
		if (!read)
			memcpy(emmc_bounce, p, k * EMMC_BLOCK);
		struct emmc_cmd c = { .index = read ? (k > 1 ? 18 : 17) : (k > 1 ? 25 : 24),
				      .arg = lba,
				      .flags = R1,
				      .blocks = k,
				      .blksz = EMMC_BLOCK,
				      .read = read,
				      .timeout_us = (read ? READ_MS : WRITE_BUSY_MS) * 1000 };
		uint32_t t0 = time_ms();
		int ret = emmc_host_send(&c);
		if (!ret && (c.resp[0] & STATUS_ERRORS)) {
			log_printf("emmc: cmd%lu lba %lu: status %08lx\n", c.index, lba, c.resp[0]);
			ret = -EIO;
		}
		if (!ret && !read) {
			ret = wait_tran(WRITE_BUSY_MS);
			uint32_t took = time_ms() - t0;
			if (took >= WRITE_SLOW_MS)
				log_printf("emmc: write of %lu blocks at %lu took %lu ms\n", k, lba,
					   took);
		}
		if (ret)
			return ret;
		if (read)
			memcpy(p, emmc_bounce, k * EMMC_BLOCK);
		p += k * EMMC_BLOCK;
		lba += k;
		n -= k;
		wdt_feed();
	}
	return 0;
}

int emmc_read(uint32_t lba, uint32_t n, void *buf)
{
	int ret = xfer(lba, n, buf, true);
	last_io_t = time_ms();
	return ret;
}

static bool guarded(uint32_t lba, uint32_t n)
{
	for (unsigned i = 0; i < nguard; i++)
		if (lba >= guard[i].first && n <= guard[i].count &&
		    lba - guard[i].first <= guard[i].count - n)
			return true;
	return update.count && lba >= update.first && n <= update.count &&
	       lba - update.first <= update.count - n;
}

int emmc_write(uint32_t lba, uint32_t n, const void *buf)
{
	if (!n || !guarded(lba, n)) {
		log_printf("emmc: write of %lu blocks at %lu refused\n", n, lba);
		return EMMC_REFUSED;
	}
	int ret = xfer(lba, n, (void *)(uintptr_t)buf, false);
	last_io_t = time_ms();
	return ret;
}

const char *emmc_get_write_partition(void)
{
	return board->store_part.name ? board->store_part.name : "cache";
}

int emmc_set_guard(const struct emmc_range *ranges, unsigned count)
{
	emmc_clear_guard();
	if (!card.ready || count > MAX_GUARD ||
	    emmc_part_find(emmc_get_write_partition(), &guard_first, &guard_count))
		return -ENODEV;
	for (unsigned i = 0; i < count; i++) {
		if (!ranges[i].count || ranges[i].first < guard_first ||
		    ranges[i].count > guard_count ||
		    ranges[i].first - guard_first > guard_count - ranges[i].count) {
			log_printf("emmc: guard range %lu+%lu outside %s\n", ranges[i].first,
				   ranges[i].count, emmc_get_write_partition());
			return -EINVAL;
		}
	}
	memcpy(guard, ranges, count * sizeof *ranges);
	nguard = count;
	return 0;
}

void emmc_update_lock(void)
{
	update = (struct emmc_range){ 0 };
}

int emmc_update_unlock(const char *partition, uint32_t count, uint32_t *first)
{
	const struct emmc_part *found = NULL;
	emmc_update_lock();
	if (!card.ready)
		return -ENODEV;
	for (unsigned i = 0; i < nparts; i++)
		if (!strcmp(parts[i].name, partition)) {
			if (found) {
				log_printf("emmc: two %s partitions\n", partition);
				return -EINVAL;
			}
			found = &parts[i];
		}
	if (!found)
		return -ENODEV;
	if (!count || count > found->count) {
		log_printf("emmc: %lu blocks do not fit %s\n", count, partition);
		return -EINVAL;
	}
	update = (struct emmc_range){ found->first, count };
	*first = found->first;
	return 0;
}

static void utf16_name(char *dst, const uint8_t *src)
{
	unsigned i;
	for (i = 0; i < 36; i++) {
		uint16_t c = (uint16_t)(src[2 * i] | src[2 * i + 1] << 8);
		if (!c)
			break;
		dst[i] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
	}
	dst[i] = 0;
}

static int table_error(const char *why)
{
	log_printf("emmc: %s\n", why);
	return -EINVAL;
}

static int gpt_load(uint32_t header_lba)
{
	uint8_t hdr[EMMC_BLOCK];
	int ret = emmc_read(header_lba, 1, hdr);
	if (ret)
		return ret;
	if (memcmp(hdr, "EFI PART", 8))
		return -EINVAL;
	uint32_t hsize = le32(hdr + 12), hcrc = le32(hdr + 16);
	if (hsize < 92 || hsize > EMMC_BLOCK)
		return table_error("bad GPT header size");
	uint8_t tmp[EMMC_BLOCK];
	memcpy(tmp, hdr, hsize);
	memset(tmp + 16, 0, 4);
	if (crc32(0, tmp, hsize) != hcrc)
		return table_error("GPT header CRC mismatch");
	if (le32(hdr + 76) || le32(hdr + 24 + 4))
		return table_error("GPT past 2 TiB");
	uint32_t entries_lba = le32(hdr + 72), count = le32(hdr + 80), esize = le32(hdr + 84),
		 ecrc = le32(hdr + 88);
	if (esize < 128 || esize > 512 || (esize & 7) || !count || count * esize > sizeof gpt_buf)
		return table_error("unsupported GPT entries");
	uint32_t blocks = (count * esize + EMMC_BLOCK - 1) / EMMC_BLOCK;
	if ((ret = emmc_read(entries_lba, blocks, gpt_buf)))
		return ret;
	if (crc32(0, gpt_buf, count * esize) != ecrc)
		return table_error("GPT entries CRC mismatch");
	nparts = 0;
	for (uint32_t i = 0; i < count && nparts < MAX_PARTS; i++) {
		const uint8_t *e = gpt_buf + i * esize;
		static const uint8_t zero[16];
		if (!memcmp(e, zero, 16))
			continue;
		uint32_t first = le32(e + 32), last = le32(e + 40);
		if (le32(e + 36) || le32(e + 44) || last < first || last >= card.sectors)
			return table_error("bad GPT entry");
		struct emmc_part *p = &parts[nparts++];
		utf16_name(p->name, e + 56);
		p->first = first;
		p->count = last - first + 1;
	}
	return 0;
}

/* A disk with the old partition table has no names: the watch's table
 * (board->part_names) gives them by partition number, counted as that
 * table counts, four in the first sector and then the chain inside the
 * extended one. An entry is a type at 4, its first sector at 8 and its
 * length at 12; in the chain the first entry is the partition, counted
 * from the sector the entry is in, and the second the next link,
 * counted from the start of the extended partition. */
#define MBR_ENTRIES    446
#define MBR_SIGNATURE  510
#define MBR_PROTECTIVE 0xee

static bool mbr_extended(uint8_t type)
{
	return type == 0x05 || type == 0x0f || type == 0x85;
}

static bool mbr_add(unsigned number, uint32_t first, uint32_t count)
{
	if (!count || first >= card.sectors || count > card.sectors - first)
		return false;
	if (nparts == MAX_PARTS)
		return true;
	struct emmc_part *p = &parts[nparts++];
	const char *name = number <= board->part_count ? board->part_names[number - 1] : "";
	if (*name)
		snprintf(p->name, sizeof p->name, "%s", name);
	else
		snprintf(p->name, sizeof p->name, "p%u", number);
	p->first = first;
	p->count = count;
	return true;
}

static int mbr_load(void)
{
	uint8_t sec[EMMC_BLOCK];
	int ret = emmc_read(0, 1, sec);
	if (ret)
		return ret;
	if (sec[MBR_SIGNATURE] != 0x55 || sec[MBR_SIGNATURE + 1] != 0xaa)
		return table_error("no MBR");
	uint32_t ext = 0, ext_count = 0;
	nparts = 0;
	for (unsigned i = 0; i < 4; i++) {
		const uint8_t *e = sec + MBR_ENTRIES + 16 * i;
		if (e[4] == MBR_PROTECTIVE)
			return table_error("protective MBR");
		if (!e[4])
			continue;
		if (mbr_extended(e[4])) {
			ext = le32(e + 8);
			ext_count = le32(e + 12);
			if (!ext || ext >= card.sectors || ext_count > card.sectors - ext)
				return table_error("bad MBR entry");
		} else if (!mbr_add(i + 1, le32(e + 8), le32(e + 12)))
			return table_error("bad MBR entry");
	}
	uint32_t cur = ext;
	for (unsigned number = 5; ext && number <= MAX_PARTS; number++) {
		if ((ret = emmc_read(cur, 1, sec)))
			return ret;
		if (sec[MBR_SIGNATURE] != 0x55 || sec[MBR_SIGNATURE + 1] != 0xaa)
			return table_error("no signature in the MBR chain");
		const uint8_t *e = sec + MBR_ENTRIES, *next = e + 16;
		uint32_t room = ext + ext_count - cur, start = le32(e + 8);
		if (e[4] && (start >= room || le32(e + 12) > room - start ||
			     !mbr_add(number, cur + start, le32(e + 12))))
			return table_error("bad entry in the MBR chain");
		uint32_t rel = le32(next + 8);
		if (!next[4] || !rel)
			break;
		if (rel >= ext_count || ext + rel <= cur)
			return table_error("bad link in the MBR chain");
		cur = ext + rel;
	}
	return 0;
}

int emmc_part_scan(void)
{
	nparts = 0;
	if (!card.ready)
		return -ENODEV;
	int ret = gpt_load(1);
	if (ret) {
		log_printf("emmc: primary GPT unusable (%d), trying the backup\n", ret);
		ret = gpt_load(card.sectors - 1);
	}
	if (ret && board->part_count) {
		log_printf("emmc: no GPT (%d), trying the old partition table\n", ret);
		ret = mbr_load();
	}
	if (ret)
		nparts = 0;
	return ret;
}

unsigned emmc_part_get_count(void)
{
	return nparts;
}

const struct emmc_part *emmc_part_get(unsigned i)
{
	return i < nparts ? &parts[i] : NULL;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	for (unsigned i = 0; i < nparts; i++)
		if (!strcmp(parts[i].name, name)) {
			*first = parts[i].first;
			*count = parts[i].count;
			return 0;
		}
	return -ENODEV;
}
