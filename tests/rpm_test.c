/* The votes sent to a faked RPM: what each chip asks for, in which set and
 * order, and that no request gets to the rail that feeds the cores. */
#include <stdio.h>
#include <string.h>
#include "soc/qcom/rpm.c"
#include "check.h"

#define FIFO_WORDS 256
#define SLEEP_VOTE (0xfc400000 + 0x1488)
#define CLK0       RPM_CLK0
#define CLK1       RPM_CLK1
#define CLK2       RPM_CLK2

struct vote {
	uint32_t set, type, id, key, value;
};

static struct port fake_port;
static uint32_t fifo[2 * FIFO_WORDS];
static uint32_t taken_index;
static struct vote votes[64];
static unsigned vote_count;
static uint32_t clock_ms;
static bool known_pmic, is_pm660, silent;
/* The vote that gets an error, counted from 1. */
static unsigned refused_vote;
static unsigned logs;

static const struct board test_board;
const struct board *board = &test_board;

static uint32_t take_word(void)
{
	uint32_t value = fifo[taken_index / 4];
	taken_index = (taken_index + 4) % (FIFO_WORDS * 4);
	return value;
}

/* A refusal is an answer like any other, with a text after the id. */
static void answer(uint32_t request_id, bool accepted)
{
	uint32_t words[18] = { [5] = RPM_REQ, 12, RPM_MSG_ID, 4, request_id };
	unsigned count = 10;
	if (!accepted) {
		static const char text[24] = "resource does not exist";
		words[6] += 8 + sizeof text;
		words[10] = 0x00727265;
		words[11] = sizeof text;
		memcpy(words + 12, text, sizeof text);
		count = ARRAY_SIZE(words);
	}
	words[0] = (count - 5) * 4;
	uint32_t index = fake_port.remote.write_index;
	for (unsigned i = 0; i < count; i++) {
		fifo[FIFO_WORDS + index / 4] = words[i];
		index = (index + 4) % (FIFO_WORDS * 4);
	}
	fake_port.remote.write_index = index;
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == SLEEP_VOTE) {
		CHECK(!value);
		return;
	}
	CHECK(addr == APCS_IPC && value == 1);
	if (taken_index == fake_port.local.write_index)
		return;
	uint32_t packet[24];
	unsigned words = 5;
	for (unsigned i = 0; i < words; i++) {
		packet[i] = take_word();
		if (!i)
			words += packet[0] / 4;
		CHECK(words <= ARRAY_SIZE(packet));
	}
	CHECK(vote_count < ARRAY_SIZE(votes));
	/* The last key is the one that tells the requests apart. */
	votes[vote_count++] = (struct vote){ packet[8], packet[9], packet[10], packet[words - 3],
					     packet[words - 1] };
	if (!silent)
		answer(packet[7], vote_count != refused_vote);
}

uint32_t readl(uint32_t addr)
{
	CHECK(!"no register is read");
	return 0;
}

uint32_t time_ms(void)
{
	return clock_ms++;
}

uint32_t time_us(void)
{
	return clock_ms * 1000;
}

bool pmic_is_known(void)
{
	return known_pmic;
}

bool pmic_is_pm660(void)
{
	return is_pm660;
}

void log_printf(const char *fmt, ...)
{
	(void)fmt;
	logs++;
}

static void start(const struct qcom_chip *new_chip, bool pm660)
{
	chip = new_chip;
	is_pm660 = pm660;
	known_pmic = ready = true;
	silent = system_votes_held = false;
	refused_vote = 0;
	vote_count = logs = 0;
	msg_id = answered_id = 0;
	memset(&fake_port, 0, sizeof fake_port);
	taken_index = 0;
	port = &fake_port;
	tx_fifo = fifo;
	rx_fifo = fifo + FIFO_WORDS;
	fifo_size = FIFO_WORDS * 4;
}

static void check_votes(const struct vote *expected, unsigned count, int line)
{
	bool same = vote_count == count && !memcmp(votes, expected, count * sizeof *expected);
	if (!same) {
		printf("%s:%d: %u votes\n", __FILE__, line, vote_count);
		for (unsigned i = 0; i < vote_count; i++)
			printf("  set %u type %08x id %u key %08x value %u\n", votes[i].set,
			       votes[i].type, votes[i].id, votes[i].key, votes[i].value);
		failures++;
	}
}

#define VOTED(expected) check_votes(expected, ARRAY_SIZE(expected), __LINE__)

#define XO_VOTES                                        \
	{ RPM_SET_ACTIVE, CLK0, 0, RPM_KEY_ENABLE, 1 }, \
		{ RPM_SET_SLEEP, CLK0, 0, RPM_KEY_ENABLE, 0 }
#define BUS_VOTES                                             \
	{ RPM_SET_SLEEP, CLK2, 0, RPM_KEY_KHZ, 100 },         \
		{ RPM_SET_SLEEP, CLK1, 1, RPM_KEY_KHZ, 100 }, \
		{ RPM_SET_SLEEP, CLK1, 0, RPM_KEY_KHZ, 100 }

static void test_sleep_votes(void)
{
	static const struct vote apq8026[] = { XO_VOTES,
					       BUS_VOTES,
					       { RPM_SET_SLEEP, CLK1, 2, RPM_KEY_KHZ, 0 } };
	static const struct vote pm8916[] = { XO_VOTES,
					      { RPM_SET_ACTIVE, RPM_SMPA, 1, RPM_KEY_CORNER, 4 },
					      { RPM_SET_SLEEP, RPM_SMPA, 1, RPM_KEY_CORNER, 0 },
					      { RPM_SET_ACTIVE, RPM_LDOA, 3, RPM_KEY_CORNER, 6 },
					      { RPM_SET_SLEEP, RPM_LDOA, 3, RPM_KEY_CORNER, 0 },
					      BUS_VOTES };
	static const struct vote pm660[] = { XO_VOTES,
					     { RPM_SET_ACTIVE, RPM_SMPA, 2, RPM_KEY_CORNER, 4 },
					     { RPM_SET_SLEEP, RPM_SMPA, 2, RPM_KEY_CORNER, 0 },
					     { RPM_SET_ACTIVE, RPM_SMPA, 3, RPM_KEY_CORNER, 6 },
					     { RPM_SET_SLEEP, RPM_SMPA, 3, RPM_KEY_CORNER, 0 },
					     { RPM_SET_SLEEP, RPM_LDOA, 13, RPM_KEY_MA, 0 },
					     BUS_VOTES };
	/* SYSMMNOC last, and the rails untouched. */
	static const struct vote sda429w[] = { XO_VOTES,
					       BUS_VOTES,
					       { RPM_SET_SLEEP, CLK1, 2, RPM_KEY_KHZ, 0 } };
	start(&chip_8026, false);
	rpm_sleep_votes();
	VOTED(apq8026);
	start(&chip_8009, false);
	rpm_sleep_votes();
	VOTED(pm8916);
	start(&chip_8009, true);
	rpm_sleep_votes();
	VOTED(pm660);
	start(&chip_429, true);
	rpm_sleep_votes();
	VOTED(sda429w);
	CHECK(!rpm_can_collapse_system());
}

/* A refused vote is logged, and the ones after it are still sent. */
static void test_refused_sleep_votes(void)
{
	start(&chip_8026, false);
	rpm_sleep_votes();
	unsigned count = vote_count;
	CHECK(!logs);
	for (unsigned refused = 1; refused <= count; refused++) {
		start(&chip_8026, false);
		refused_vote = refused;
		rpm_sleep_votes();
		CHECK(vote_count == count && logs == 1);
	}
}

static void test_system_votes(void)
{
	static const struct vote expected[] = {
		{ RPM_SET_ACTIVE, RPM_SMPA, 2, 0x6c766c76, 384 },
		{ RPM_SET_ACTIVE, RPM_SMPA, 1, 0x6c766c76, 384 },
		{ RPM_SET_SLEEP, RPM_SMPA, 1, 0x6c766c76, 16 },
		{ RPM_SET_SLEEP, RPM_SMPA, 2, 0x6c766c76, 16 },
	};
	start(&chip_429, true);
	rpm_system_sleep_votes();
	VOTED(expected);
	CHECK(rpm_can_collapse_system());
	rpm_system_sleep_votes();
	CHECK(vote_count == ARRAY_SIZE(expected));

	/* No retention without both active votes, and another try later. */
	for (unsigned refused = 1; refused <= ARRAY_SIZE(expected); refused++) {
		start(&chip_429, true);
		refused_vote = refused;
		rpm_system_sleep_votes();
		check_votes(expected, refused, __LINE__);
		CHECK(!rpm_can_collapse_system());
		refused_vote = 0;
		rpm_system_sleep_votes();
		CHECK(vote_count == refused + ARRAY_SIZE(expected) && rpm_can_collapse_system());
	}
}

static void test_other_rails(void)
{
	start(&chip_429, true);
	for (uint32_t rail = 0; rail < 32; rail++) {
		bool accepted = rail == 1 || rail == 2;
		vote_count = 0;
		CHECK(level_vote(RPM_SET_ACTIVE, rail, LEVEL_TURBO) == (accepted ? 0 : -ENODEV));
		CHECK(level_vote(RPM_SET_SLEEP, rail, LEVEL_RETENTION) == (accepted ? 0 : -ENODEV));
		CHECK(vote_count == (accepted ? 2 : 0));
	}
	/* The other ways to a rail stay closed to the three. */
	vote_count = 0;
	for (uint32_t rail = 1; rail <= 3; rail++) {
		uint32_t level[3] = { RPM_KEY_LEVEL, 4, LEVEL_TURBO };
		CHECK(rpm_request(RPM_SMPA, rail, level, 1) == -ENODEV);
		CHECK(rpm_regulator_voltage(RPM_SMPA, rail, 800000) == -ENODEV);
		CHECK(rpm_smps_enable(rail, 800000, 10) == -ENODEV);
		CHECK(rpm_smps_disable(rail) == -ENODEV);
	}
	CHECK(!vote_count);

	/* On the APQ8009W's PM660, S1 feeds the cores. */
	start(&chip_8009, true);
	rpm_system_sleep_votes();
	CHECK(!vote_count && !rpm_can_collapse_system());
	start(&chip_8026, false);
	rpm_system_sleep_votes();
	CHECK(!vote_count && !rpm_can_collapse_system());
	start(&chip_429, false);
	rpm_system_sleep_votes();
	CHECK(!vote_count && !rpm_can_collapse_system());
}

/* A request the RPM has not answered yet. */
static void test_pending(void)
{
	start(&chip_429, true);
	rpm_system_sleep_votes();
	silent = true;
	CHECK(rpm_smps_disable(5) == -ETIMEDOUT);
	CHECK(!rpm_can_collapse_system());
}

int main(void)
{
	test_sleep_votes();
	test_refused_sleep_votes();
	test_system_votes();
	test_other_rails();
	test_pending();
	printf("rpm_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
