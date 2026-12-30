/* Resource requests to the RPM processor over its shared-memory channel.
 * SMEM holds an allocation table; item 13 lists the SMD
 * channels, item 14+cid the channel's two stream descriptors (ours, then
 * the RPM's; eleven words each), item 338+cid the FIFO pair. A packet is
 * a five-word header (length first) plus payload; the RPM is told about
 * new data through the APCS IPC register and answers in the second FIFO.
 * Regulators on this SoC are RPM resources, so enabling an LDO is such a
 * request: type "ldoa"/"vsa", the regulator number, key "swen" = 1. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"

#define SMEM_ALLOC_TABLE       (chip->smem + 0xd0)
#define SMEM_CHANNEL_ALLOC_TBL 13
#define SMEM_SMD_BASE_ID       14
#define SMEM_SMD_FIFO_BASE_ID  338
#define SMD_EDGE_RPM           15
#define SS_OPENING             1
#define SS_OPENED              2
#define RPM_REQ                0x00716572u
#define RPM_MSG_ID             0x2367736du
#define RPM_ACK_LEN            12 /* the message id alone, no error text after it */
#define RPM_SET_ACTIVE         0
#define RPM_SET_SLEEP          1

struct alloc_entry {
	uint32_t allocated, offset, size, base_ext;
};

struct chan_alloc {
	char name[20];
	uint32_t cid, ctype, ref_count;
};

struct stream {
	uint32_t state, dsr, cts, cd, ri, data_written, data_read, state_updated, mask_recv_intr,
		read_index, write_index;
};

struct port {
	struct stream local, remote;
};

static volatile struct port *port;
static volatile uint32_t *tx_fifo, *rx_fifo;
static uint32_t fifo_size, msg_id, answered_id;
static bool ready, rejected, system_votes_held;

/* An entry's base_ext names an auxiliary region (the RPM's message RAM
 * for the RPM edge), by its physical address; otherwise the offset is
 * from SMEM. */
static void *smem_item(unsigned id, uint32_t *size)
{
	volatile struct alloc_entry *e =
		(volatile struct alloc_entry *)(uintptr_t)(SMEM_ALLOC_TABLE + id * 16);
	if (!e->allocated || !e->size)
		return NULL;
	if (size)
		*size = e->size;
	uint32_t base = e->base_ext ? e->base_ext + chip->io_offset : chip->smem;
	log_printf("smem: item %u at %08lx + %08lx size %08lx (ext %08lx)\n", id, base, e->offset,
		   e->size, e->base_ext);
	return (void *)(uintptr_t)(base + e->offset);
}

/* The hardware platform in the chip's description: the third word after
 * the 32-byte build id, and its subtype three words on. 0 if there is
 * none. */
#define SMEM_SOCINFO        137
#define SOCINFO_HW_PLATFORM 13
#define SOCINFO_HW_SUBTYPE  16

static uint32_t socinfo(unsigned word)
{
	uint32_t size = 0;
	volatile uint32_t *info = smem_item(SMEM_SOCINFO, &size);
	return info && size > word * 4 ? info[word] : 0;
}

uint32_t smem_read_hw_platform(void)
{
	return socinfo(SOCINFO_HW_PLATFORM);
}

uint32_t smem_read_hw_subtype(void)
{
	return socinfo(SOCINFO_HW_SUBTYPE);
}

static void notify(void)
{
	dsb();
	writel(1, APCS_IPC);
}

bool rpm_init(void)
{
	uint32_t size;
	volatile struct chan_alloc *tbl = smem_item(SMEM_CHANNEL_ALLOC_TBL, &size);
	if (!tbl) {
		volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)chip->smem;
		log_printf(
			"smem %08lx: ver %08lx %08lx heap %lu/%08lx/%08lx item13 %08lx %08lx %08lx item14 %08lx %08lx %08lx\n",
			chip->smem, w[16], w[17], w[48], w[49], w[50], w[52 + 13 * 4],
			w[53 + 13 * 4], w[54 + 13 * 4], w[52 + 14 * 4], w[53 + 14 * 4],
			w[54 + 14 * 4]);
		log_printf("rpm: no channel table in smem\n");
		return false;
	}
	int cid = -1;
	for (unsigned i = 0; i < size / sizeof(struct chan_alloc); i++) {
		if ((tbl[i].ctype & 0xff) == SMD_EDGE_RPM &&
		    !strncmp((const char *)tbl[i].name, "rpm_requests", 12)) {
			cid = (int)tbl[i].cid;
			break;
		}
	}
	if (cid < 0) {
		log_printf("rpm: no rpm_requests channel\n");
		return false;
	}
	uint32_t info_size = 0;
	port = smem_item(SMEM_SMD_BASE_ID + cid, &info_size);
	volatile uint32_t *fifo = smem_item(SMEM_SMD_FIFO_BASE_ID + cid, &size);
	if (!port || !fifo) {
		log_printf("rpm: channel %d has no descriptors\n", cid);
		return false;
	}
	fifo_size = size / 2;
	tx_fifo = fifo;
	rx_fifo = fifo + fifo_size / 4;
	log_printf(
		"rpm: channel %d info %lu fifo %lu, local state %lu remote %lu, idx %lu/%lu %lu/%lu\n",
		cid, info_size, fifo_size, port->local.state, port->remote.state,
		port->local.write_index, port->remote.read_index, port->remote.write_index,
		port->local.read_index);
	if (port->local.state != SS_OPENED) {
		port->local.mask_recv_intr = 1;
		port->local.state = SS_OPENING;
		port->local.dsr = port->local.cts = port->local.cd = 1;
		port->local.write_index = 0;
		port->remote.read_index = 0;
		port->local.state_updated = 1;
		notify();
		uint32_t t0 = time_ms();
		while (port->remote.state != SS_OPENING && port->remote.state != SS_OPENED &&
		       time_ms() - t0 < 500)
			;
		log_printf("rpm: remote state %lu after %lu ms\n", port->remote.state,
			   time_ms() - t0);
		port->local.state = SS_OPENED;
		port->local.state_updated = 1;
		notify();
		t0 = time_ms();
		while (port->remote.state != SS_OPENED && time_ms() - t0 < 500)
			;
		log_printf("rpm: opened, remote state %lu after %lu ms\n", port->remote.state,
			   time_ms() - t0);
	}
	ready = port->remote.state == SS_OPENED;
	return ready;
}

static void fifo_write(const uint32_t *src, unsigned words)
{
	uint32_t w = port->local.write_index;
	for (unsigned i = 0; i < words; i++) {
		tx_fifo[w / 4] = src[i];
		w += 4;
		if (w >= fifo_size)
			w = 0;
	}
	port->local.write_index = w;
}

static void fifo_read(uint32_t *dst, unsigned words)
{
	uint32_t r = port->remote.read_index;
	for (unsigned i = 0; i < words; i++) {
		dst[i] = rx_fifo[r / 4];
		r += 4;
		if (r >= fifo_size)
			r = 0;
	}
	port->remote.read_index = r;
}

static uint32_t rx_avail(void)
{
	uint32_t w = port->remote.write_index, r = port->remote.read_index;
	return w >= r ? w - r : fifo_size - r + w;
}

static int send_request(uint32_t set, uint32_t type, uint32_t resource, const uint32_t *kvp,
			unsigned nkvp)
{
	if (!ready)
		return -ENODEV;
	uint32_t pkt[5 + 7 + 3 * 4];
	unsigned n = 0;
	uint32_t data_len = nkvp * 12;
	pkt[n++] = 28 + data_len;
	pkt[n++] = 0;
	pkt[n++] = 0;
	pkt[n++] = 0;
	pkt[n++] = 0;
	pkt[n++] = RPM_REQ;
	pkt[n++] = 20 + data_len;
	pkt[n++] = ++msg_id;
	pkt[n++] = set;
	pkt[n++] = type;
	pkt[n++] = resource;
	pkt[n++] = data_len;
	for (unsigned i = 0; i < nkvp * 3; i++)
		pkt[n++] = kvp[i];
	port->remote.data_read = 0;
	fifo_write(pkt, n);
	port->local.data_written = 1;
	port->local.mask_recv_intr = 0;
	notify();
	uint32_t t0 = time_ms();
	while (rx_avail() < 20) {
		if (time_ms() - t0 > 500) {
			log_printf("rpm: no answer to msg %lu\n", msg_id);
			return -ETIMEDOUT;
		}
	}
	uint32_t hdr[5], resp[8] = { 0 };
	fifo_read(hdr, 5);
	while (rx_avail() < hdr[0] && time_ms() - t0 < 500)
		;
	unsigned words = hdr[0] / 4;
	if (words > 8)
		words = 8;
	fifo_read(resp, words);
	/* An error's text can be longer, and the next answer comes after it. */
	for (uint32_t skipped; words < hdr[0] / 4 && rx_avail(); words++)
		fifo_read(&skipped, 1);
	rejected = resp[1] != RPM_ACK_LEN;
	port->remote.data_written = 0;
	port->local.data_read = 1;
	notify();
	if (resp[0] != RPM_REQ || resp[2] != RPM_MSG_ID || resp[4] != msg_id)
		log_printf("rpm: msg %lu -> %lu bytes: %08lx %08lx %08lx %08lx %08lx\n", msg_id,
			   hdr[0], resp[0], resp[1], resp[2], resp[3], resp[4]);
	if (resp[0] != RPM_REQ)
		return -EIO;
	answered_id = resp[4];
	return 0;
}

static int request(uint32_t set, uint32_t type, uint32_t resource, const uint32_t *kvp,
		   unsigned nkvp)
{
	bool rail = type == RPM_LDOA || type == RPM_SMPA || type == RPM_VSA;
	if (rail && !(pmic_is_known() && chip_can_vote_rail(type, resource)))
		return -ENODEV;
	return send_request(set, type, resource, kvp, nkvp);
}

static int require_accepted(int ret)
{
	return ret ? ret : rejected ? -EIO : 0;
}

int rpm_request(uint32_t type, uint32_t id, const uint32_t *kvp, unsigned nkvp)
{
	return request(RPM_SET_ACTIVE, type, id, kvp, nkvp);
}

static int regulator_vote(uint32_t set, uint32_t type, uint32_t regulator, bool enabled)
{
	uint32_t kvp[3] = { 0x6e657773, 4, enabled };
	return request(set, type, regulator, kvp, 1);
}

int rpm_regulator_enable(uint32_t type, uint32_t regulator)
{
	return regulator_vote(RPM_SET_ACTIVE, type, regulator, true);
}

int rpm_regulator_disable(uint32_t type, uint32_t regulator)
{
	return regulator_vote(RPM_SET_ACTIVE, type, regulator, false);
}

int rpm_regulator_voltage(uint32_t type, uint32_t id, uint32_t uv)
{
	uint32_t kvp[3] = { 0x00007675, 4, uv };
	return rpm_request(type, id, kvp, 1);
}

/* A vote in the sleep set keeps a regulator on while the apps processor
 * is asleep; without one the RPM applies only the other masters' votes. */
int rpm_regulator_sleep_enable(uint32_t type, uint32_t regulator)
{
	return regulator_vote(RPM_SET_SLEEP, type, regulator, true);
}

static int rpm_regulator_sleep_disable(uint32_t type, uint32_t regulator)
{
	return regulator_vote(RPM_SET_SLEEP, type, regulator, false);
}

/* Bus and memory clocks: an RPM vote outlives a warm reset, so set the
 * apps processor's votes explicitly at boot. */
#define RPM_CLK1     0x316b6c63u
#define RPM_CLK2     0x326b6c63u
#define RPM_KEY_SWEN 0x6e657773u
#define RPM_KEY_KHZ  0x007a484bu
#define RPM_KEY_LSMD 0x646d736cu
#define RPM_KEY_UV   0x00007675u

static int rpm_clock_rate(uint32_t type, uint32_t clock, uint32_t khz)
{
	uint32_t kvp[6] = { RPM_KEY_SWEN, 4, 1, RPM_KEY_KHZ, 4, khz };
	return rpm_request(type, clock, kvp, 2);
}

void rpm_bus_votes(void)
{
	uint32_t t0 = time_us();
	int failed = !!rpm_clock_rate(RPM_CLK2, 0, 200000);
	failed += !!rpm_clock_rate(RPM_CLK1, 1, 100000);
	failed += !!rpm_clock_rate(RPM_CLK1, 0, 50000);
	if (chip->cnoc)
		failed += !!rpm_clock_rate(RPM_CLK1, 2, 50000);
	log_printf("rpm: bus votes in %lu us, %d not acknowledged\n", time_us() - t0, failed);
}

/* Requests in the sleep set apply while the CPU cluster is powered down
 * with the RPM's help; without one the active set request stays in
 * force. The crystal is voted on in the active set only, as the vendor
 * kernels do, so the RPM can turn it off and turns it back on for the
 * wake-up. */
#define RPM_CLK0       0x306b6c63u
#define RPM_KEY_ENABLE 0x62616e45u

int regulator_disable(uint32_t regulator)
{
	int ret = rpm_regulator_disable(RPM_LDOA, regulator);
	return ret ? ret : rpm_regulator_sleep_disable(RPM_LDOA, regulator);
}

/* On in both sets, in high power mode. The voltage comes first: the RPM
 * would otherwise use its own minimum, below the bootloader's. A rail
 * the bootloader enabled itself looks off to the RPM, so an off vote
 * only works after this one. */
int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	uint32_t kvp[6] = { RPM_KEY_LSMD, 4, 1, RPM_KEY_UV, 4, voltage_uv };
	int ret = request(RPM_SET_ACTIVE, RPM_LDOA, regulator, kvp, 2);
	if (!ret)
		ret = request(RPM_SET_SLEEP, RPM_LDOA, regulator, kvp, 2);
	if (!ret)
		ret = rpm_regulator_enable(RPM_LDOA, regulator);
	return ret ? ret : rpm_regulator_sleep_enable(RPM_LDOA, regulator);
}

/* A load vote in both sets, with the mode the vendor kernel picks for it
 * from the rail's threshold. */
#define RPM_KEY_MA 0x0000616du

int rpm_regulator_load(uint32_t id, uint32_t ma, bool high)
{
	uint32_t kvp[6] = { RPM_KEY_LSMD, 4, high, RPM_KEY_MA, 4, ma };
	int ret = request(RPM_SET_ACTIVE, RPM_LDOA, id, kvp, 2);
	return ret ? ret : request(RPM_SET_SLEEP, RPM_LDOA, id, kvp, 2);
}

int rpm_smps_enable(uint32_t smps, uint32_t voltage_uv, uint32_t load_ma)
{
	uint32_t kvp[9] = { RPM_KEY_SWEN, 4, 1, RPM_KEY_UV, 4, voltage_uv, RPM_KEY_MA, 4, load_ma };
	int ret = request(RPM_SET_ACTIVE, RPM_SMPA, smps, kvp, 3);
	return ret ? ret : request(RPM_SET_SLEEP, RPM_SMPA, smps, kvp, 3);
}

int rpm_smps_disable(uint32_t smps)
{
	uint32_t kvp[6] = { RPM_KEY_SWEN, 4, 0, RPM_KEY_MA, 4, 0 };
	int ret = request(RPM_SET_ACTIVE, RPM_SMPA, smps, kvp, 2);
	return ret ? ret : request(RPM_SET_SLEEP, RPM_SMPA, smps, kvp, 2);
}

void rpm_unused_rails_off(void)
{
	for (unsigned i = 0; i < sizeof board->unused_ldos && board->unused_ldos[i]; i++)
		if (regulator_disable(board->unused_ldos[i]))
			log_printf("rpm: l%u off not acknowledged\n", board->unused_ldos[i]);
}

#define APCS_CLOCK_SLEEP_ENA_VOTE GCC(chip->sleep_vote)

/* The APQ8009W's logic (CX: PM8916 S1, PM660 S2) and memory (MX: PM8916
 * L3, PM660 S3) rails while awake at the vendor kernel's corners, normal
 * and super turbo: after the RPM has lowered them to retention it raises
 * them only to the active votes. The RPM takes the corner less one. */
#define RPM_KEY_CORNER     0x6e726f63u
#define CORNER_NONE        1
#define CORNER_NORMAL      5
#define CORNER_SUPER_TURBO 7

static void rail_votes(void)
{
	static const uint32_t pm8916[2][3] = { { RPM_SMPA, 1, CORNER_NORMAL },
					       { RPM_LDOA, 3, CORNER_SUPER_TURBO } },
			      pm660[2][3] = { { RPM_SMPA, 2, CORNER_NORMAL },
					      { RPM_SMPA, 3, CORNER_SUPER_TURBO } };
	const uint32_t (*rails)[3] = pmic_is_pm660() ? pm660 : pm8916;
	for (unsigned i = 0; i < 2; i++) {
		uint32_t on[3] = { RPM_KEY_CORNER, 4, rails[i][2] - CORNER_NONE },
			 off[3] = { RPM_KEY_CORNER, 4, 0 };
		if (request(RPM_SET_ACTIVE, rails[i][0], rails[i][1], on, 1) ||
		    request(RPM_SET_SLEEP, rails[i][0], rails[i][1], off, 1))
			log_printf("rpm: rail corner vote %u not acknowledged\n", i);
	}
}

/* The SDA429W's logic (CX) and memory (MX) rails take a level. This is the
 * only way past chip_can_vote_rail, as the rail after them feeds the cores. */
#define RPM_KEY_LEVEL 0x6c766c76u
#define SMPS_CX       1
#define SMPS_MX       2

enum rail_level {
	LEVEL_RETENTION = 16,
	LEVEL_TURBO = 384
};

static int level_vote(uint32_t set, uint32_t smps, enum rail_level level)
{
	if (!chip_is_429() || !pmic_is_pm660() || (smps != SMPS_CX && smps != SMPS_MX))
		return -ENODEV;
	uint32_t kvp[3] = { RPM_KEY_LEVEL, 4, level };
	return require_accepted(send_request(set, RPM_SMPA, smps, kvp, 1));
}

void rpm_system_sleep_votes(void)
{
	if (system_votes_held)
		return;
	/* Without the active votes the rails would stay at retention after a
	 * wake. The memory may never be below the logic. */
	if (level_vote(RPM_SET_ACTIVE, SMPS_MX, LEVEL_TURBO) ||
	    level_vote(RPM_SET_ACTIVE, SMPS_CX, LEVEL_TURBO) ||
	    level_vote(RPM_SET_SLEEP, SMPS_CX, LEVEL_RETENTION) ||
	    level_vote(RPM_SET_SLEEP, SMPS_MX, LEVEL_RETENTION)) {
		log_printf("rpm: rail level votes not acknowledged, no system collapse\n");
		return;
	}
	system_votes_held = true;
}

bool rpm_can_collapse_system(void)
{
	return system_votes_held && answered_id == msg_id;
}

void rpm_sleep_votes(void)
{
	/* The bus clocks in sleep as Linux leaves them: BIMC, SNOC and
	 * PNOC at 100 kHz, CNOC or SYSMMNOC without a vote. */
	static const struct {
		uint32_t type, id, khz;
	} bus[] = {
		{ RPM_CLK2, 0, 100 },
		{ RPM_CLK1, 1, 100 },
		{ RPM_CLK1, 0, 100 },
		{ RPM_CLK1, 2, 0 },
	};

	uint32_t on[3] = { RPM_KEY_ENABLE, 4, 1 }, off[3] = { RPM_KEY_ENABLE, 4, 0 };
	if (require_accepted(request(RPM_SET_ACTIVE, RPM_CLK0, 0, on, 1)))
		log_printf("rpm: crystal vote not accepted\n");
	if (require_accepted(request(RPM_SET_SLEEP, RPM_CLK0, 0, off, 1)))
		log_printf("rpm: crystal sleep vote not accepted\n");
	if (chip == &chip_8009)
		rail_votes();
	uint32_t lpm[12] = { RPM_KEY_SWEN, 4, 1,       RPM_KEY_LSMD, 4, 0,
			     RPM_KEY_UV,   4, 1800000, RPM_KEY_MA,   4, 0 };
	if (chip == &chip_8009 && pmic_is_pm660() && request(RPM_SET_SLEEP, RPM_LDOA, 13, lpm, 4))
		log_printf("rpm: l13 sleep vote not acknowledged\n");
	for (unsigned i = 0; i < (chip->cnoc || chip->sysmmnoc ? 4u : 3u); i++) {
		uint32_t khz[3] = { RPM_KEY_KHZ, 4, bus[i].khz };
		if (require_accepted(request(RPM_SET_SLEEP, bus[i].type, bus[i].id, khz, 1)))
			log_printf("rpm: sleep vote for bus %u not accepted\n", i);
	}
	if (chip->sleep_vote)
		writel(0, APCS_CLOCK_SLEEP_ENA_VOTE);
}
