/*
 * The format hunt, driven by frame bytes.
 *
 * SPDX-License-Identifier: MIT
 *
 * A peer sends whole 256-byte exchanges in format S, in format P, or as
 * noise. Each is judged in the format this side armed for it, as
 * m7/src/x8h7_slave_thread.c judges it, and the verdict feeds the hunt in
 * shared/x8h7_xchg.c. The bytes on the wire are the reference, and the
 * thread may judge up to `lag` exchanges late.
 *
 * See docs/notes/shared/x8h7_hunt_selftest.md, "What this adds".
 */

#include "x8h7.h"
#include "x8h7_xchg.h"

#include <string.h>

const char *x8h7_hunt_selftest_failed_case = NULL;

static int fails;

#define CHECK(cond, name)                                            \
	do {                                                         \
		if (!(cond)) {                                       \
			if (x8h7_hunt_selftest_failed_case == NULL) { \
				x8h7_hunt_selftest_failed_case = (name); \
			}                                            \
			fails++;                                     \
		}                                                    \
	} while (0)

#define WIRE_BYTES   X8H7_STOCK_BYTES
#define WIRE_WORDS   (WIRE_BYTES / X8H7_WORD_BYTES)
/* Format P arms one word short: the engine never moves the check word. */
#define P_ARMED_WORDS (WIRE_WORDS - 1u)

/* Exchanges per case: long enough that a late switch would show. */
#define RUN_EXCHANGES 2000u

/* ------------------------------------------------------------ the check */

/* Table-driven, because the emulator runs over 100,000 of these. */
static uint32_t crc_table[256];

static void crc_table_init(void)
{
	uint32_t n;
	uint32_t reg;
	int bit;

	for (n = 0; n < 256u; n++) {
		reg = n << 24;
		for (bit = 0; bit < 8; bit++) {
			reg = (reg & 0x80000000u)
			      ? (reg << 1) ^ (uint32_t)X8H7_CHECK_POLY
			      : (reg << 1);
		}
		crc_table[n] = reg;
	}
}

static uint32_t crc_mpeg2(uint32_t crc, const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		crc = (crc << 8) ^ crc_table[((crc >> 24) ^ p[i]) & 0xFFu];
	}
	return crc;
}

/* ---------------------------------------------------------------- peers */

/* PEER_P_LOSSY is format P with one exchange in four replaced by noise. */
enum peer_kind { PEER_S, PEER_P, PEER_NOISE, PEER_P_LOSSY };

static uint32_t noise_state;

static uint8_t noise_byte(void)
{
	/* xorshift32: fixed seed, so a run is the same every time. */
	noise_state ^= noise_state << 13;
	noise_state ^= noise_state >> 17;
	noise_state ^= noise_state << 5;
	return (uint8_t)noise_state;
}

/*
 * A frame as the builder lays it out, with payload that varies by exchange.
 * Every third exchange is empty, because idle traffic is most of what a
 * link carries and an empty frame has to pass in its own format too.
 *
 * EVERY DECLARED SIZE THE STOCK CAP ALLOWS, 4 to 248, and one of them
 * matters most. A header read in the other format still agrees with its
 * check, because 0x5555 reads the same with its bytes swapped; the size
 * reads swapped too, and fits under the cap only when it was 85. So a
 * frame declaring 85 is the one only the rest of the test can refuse.
 */
static void build_frame(uint32_t k, uint8_t *buf, size_t cap)
{
	struct x8h7_builder b;
	uint8_t data[X8H7_STOCK_MAX_DECLARED - X8H7_SUBHDR_BYTES];
	size_t total = 0;
	uint16_t len = (uint16_t)(k % (sizeof(data) + 1u));
	uint16_t i;

	for (i = 0; i < len; i++) {
		data[i] = (uint8_t)(k + i);
	}
	memset(buf, 0, cap);
	(void)x8h7_begin(&b, buf, cap);
	if (k % 3u != 0u) {
		(void)x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, data, len);
	}
	(void)x8h7_finish(&b, &total);
}

static void peer_exchange(enum peer_kind kind, uint32_t k, uint8_t *wire)
{
	uint8_t mem[WIRE_BYTES];
	uint32_t crc;
	uint32_t w;
	uint32_t i;

	if (kind == PEER_P_LOSSY) {
		kind = (k % 4u == 3u) ? PEER_NOISE : PEER_P;
	}

	switch (kind) {
	case PEER_S:
		/* The stock driver's idle frame is all zero, header included. */
		if (k % 3u == 0u) {
			memset(wire, 0, WIRE_BYTES);
		} else {
			build_frame(k, wire, WIRE_BYTES);
		}
		return;
	case PEER_P:
		build_frame(k, mem, (size_t)P_ARMED_WORDS * X8H7_WORD_BYTES);
		memset(&mem[P_ARMED_WORDS * X8H7_WORD_BYTES], 0,
		       X8H7_WORD_BYTES);
		for (w = 0; w < WIRE_WORDS; w++) {
			for (i = 0; i < X8H7_WORD_BYTES; i++) {
				wire[w * 4u + i] = mem[w * 4u + 3u - i];
			}
		}
		crc = crc_mpeg2(0xFFFFFFFFu, wire,
				(size_t)P_ARMED_WORDS * X8H7_WORD_BYTES);
		wire[WIRE_BYTES - 4u] = (uint8_t)(crc >> 24);
		wire[WIRE_BYTES - 3u] = (uint8_t)(crc >> 16);
		wire[WIRE_BYTES - 2u] = (uint8_t)(crc >> 8);
		wire[WIRE_BYTES - 1u] = (uint8_t)crc;
		return;
	case PEER_NOISE:
	default:
		for (i = 0; i < WIRE_BYTES; i++) {
			wire[i] = noise_byte();
		}
		return;
	}
}

/* ------------------------------------------------------------ this side */

/* The thread's verdict on one exchange, in the format it was armed in. */
static int judge(uint8_t format, const uint8_t *wire)
{
	uint8_t mem[WIRE_BYTES];
	uint16_t size;
	uint32_t crc;
	uint32_t got;
	uint32_t w;
	uint32_t i;

	if (format == X8H7X_FORMAT_S) {
		return x8h7_stock_valid(wire, WIRE_BYTES, &size) == X8H7_OK;
	}

	for (w = 0; w < WIRE_WORDS; w++) {
		for (i = 0; i < X8H7_WORD_BYTES; i++) {
			mem[w * 4u + 3u - i] = wire[w * 4u + i];
		}
	}
	/* The peripheral's check: the armed words against the word after. */
	crc = crc_mpeg2(0xFFFFFFFFu, wire,
			(size_t)P_ARMED_WORDS * X8H7_WORD_BYTES);
	got = (uint32_t)mem[WIRE_BYTES - 4u] |
	      (uint32_t)mem[WIRE_BYTES - 3u] << 8 |
	      (uint32_t)mem[WIRE_BYTES - 2u] << 16 |
	      (uint32_t)mem[WIRE_BYTES - 1u] << 24;
	if (crc != got) {
		return 0;
	}
	/* Then the header, and a declared size inside the region carried. */
	if (x8h7_parse_header(mem, &size, NULL) != X8H7_OK) {
		return 0;
	}
	return size <= P_ARMED_WORDS * X8H7_WORD_BYTES - X8H7_HDR_BYTES;
}

struct sim {
	struct x8h7x x;
	struct x8h7x_arm a;
	uint32_t lag;
	/* Verdicts not yet handed to the hunt, oldest first. */
	uint8_t queue[X8H7X_RX_DEPTH_MAX + 1u];
	uint32_t queued;
	uint32_t k;
	uint32_t valid;
	uint32_t armed;
	/* The exchange index at which each format was last armed anew. */
	uint32_t last_switch_k;
};

static void sim_init(struct sim *s, uint8_t format, uint32_t lag)
{
	memset(s, 0, sizeof(*s));
	x8h7x_init_as(&s->x, &s->a, format);
	s->lag = lag;
}

/* One exchange: clocked in the armed format, completed, then judged. */
static void sim_step(struct sim *s, enum peer_kind kind)
{
	uint8_t wire[WIRE_BYTES];
	uint8_t format = s->a.format;
	uint16_t moved = s->a.len_frames;
	uint8_t slot;
	int rc;
	uint32_t i;

	peer_exchange(kind, s->k, wire);

	rc = x8h7x_exchange_done(&s->x, moved, &s->a);
	if (rc == X8H7X_TAKEN && x8h7x_rx_take(&s->x, &slot)) {
		x8h7x_rx_release(&s->x);
	}
	if (rc == X8H7X_TAKEN && s->a.len_frames != 0u) {
		s->armed++;
	}
	if (s->a.format != format) {
		s->last_switch_k = s->k + 1u;
	}

	s->queue[s->queued++] = (uint8_t)judge(format, wire);
	if (s->queued > s->lag) {
		if (s->queue[0] != 0u) {
			s->valid++;
			x8h7x_note_valid(&s->x);
		} else {
			(void)x8h7x_note_invalid(&s->x);
		}
		for (i = 1; i < s->queued; i++) {
			s->queue[i - 1u] = s->queue[i];
		}
		s->queued--;
	}
	s->k++;
}

static void sim_run(struct sim *s, enum peer_kind kind, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n; i++) {
		sim_step(s, kind);
	}
}

static uint32_t switches(const struct sim *s)
{
	return s->x.stats.to_project + s->x.stats.to_stock;
}

/* ---------------------------------------------------------------- cases */

/* Each frame passes in its own format and fails in the other. */
static void cross_judgments(void)
{
	uint8_t wire[WIRE_BYTES];
	uint32_t k;
	uint32_t ok_s = 0, ok_p = 0, s_as_p = 0, p_as_s = 0;
	uint32_t noise_s = 0, noise_p = 0;

	for (k = 0; k < RUN_EXCHANGES; k++) {
		peer_exchange(PEER_S, k, wire);
		ok_s += (uint32_t)judge(X8H7X_FORMAT_S, wire);
		s_as_p += (uint32_t)judge(X8H7X_FORMAT_P, wire);
		peer_exchange(PEER_P, k, wire);
		ok_p += (uint32_t)judge(X8H7X_FORMAT_P, wire);
		p_as_s += (uint32_t)judge(X8H7X_FORMAT_S, wire);
		peer_exchange(PEER_NOISE, k, wire);
		noise_s += (uint32_t)judge(X8H7X_FORMAT_S, wire);
		noise_p += (uint32_t)judge(X8H7X_FORMAT_P, wire);
	}
	CHECK(ok_s == RUN_EXCHANGES,
	      "every format S exchange, idle ones included, passes in format S");
	CHECK(ok_p == RUN_EXCHANGES,
	      "every format P exchange, empty ones included, passes in format P");
	CHECK(s_as_p == 0u,
	      "MUST REJECT every format S exchange in format P, the all-zero idle frame included");
	CHECK(p_as_s == 0u,
	      "MUST REJECT every format P exchange in format S");
	CHECK(noise_s == 0u && noise_p == 0u,
	      "MUST REJECT noise in both formats");
}

static void hunt_at_lag(uint32_t lag)
{
	/* Static: the emulated target's main stack is small. */
	static struct sim s;
	/* The first exchange armed in the new format, from the boundary rule:
	 * the run's last failure is judged after exchange IDLE_LIMIT - 1 + lag
	 * completes, and the switch comes in at the completion after that. */
	uint32_t first_new = X8H7X_IDLE_LIMIT + 1u + lag;
	/* Exchanges of the old format judged after the switch. */
	uint32_t carried = lag + 1u;
	int settles = carried < X8H7X_IDLE_LIMIT;

	/* A peer in the boot format: nothing moves. */
	sim_init(&s, X8H7X_FORMAT_S, lag);
	sim_run(&s, PEER_S, RUN_EXCHANGES);
	CHECK(switches(&s) == 0u && s.a.format == X8H7X_FORMAT_S,
	      "a stock peer keeps format S, with no switch");
	CHECK(s.valid + lag == RUN_EXCHANGES,
	      "and every exchange it sent is valid");

	if (!settles) {
		/*
		 * THE LIMIT OF THE DESIGN. With this many old-format exchanges
		 * judged after the switch, the new format's run reaches the
		 * limit before any exchange in it is judged, so it is
		 * abandoned whatever the peer speaks.
		 */
		sim_init(&s, X8H7X_FORMAT_S, lag);
		sim_run(&s, PEER_P, RUN_EXCHANGES);
		CHECK(s.valid < RUN_EXCHANGES / 2u,
		      "at a lag of the run limit the hunt does not settle");
		return;
	}

	/* Format S to P: a project peer from boot. */
	sim_init(&s, X8H7X_FORMAT_S, lag);
	sim_run(&s, PEER_P, RUN_EXCHANGES);
	CHECK(s.x.stats.to_project == 1u && s.x.stats.to_stock == 0u,
	      "a project peer moves format S to P once");
	CHECK(s.last_switch_k == first_new,
	      "at the exchange the boundary rule predicts");
	CHECK(s.a.format == X8H7X_FORMAT_P &&
	      s.valid + first_new + lag == RUN_EXCHANGES,
	      "and every exchange after it is valid");
	CHECK(s.x.stats.reverts == 0u, "with no length revert");

	/* Format P to S: a stock peer against a side started in P. */
	sim_init(&s, X8H7X_FORMAT_P, lag);
	sim_run(&s, PEER_S, RUN_EXCHANGES);
	CHECK(s.x.stats.to_stock == 1u && s.x.stats.to_project == 0u,
	      "a stock peer moves format P to S once");
	CHECK(s.last_switch_k == first_new && s.a.format == X8H7X_FORMAT_S,
	      "at the same exchange, and stays");
	CHECK(s.x.stats.reverts == 0u, "with no length revert");

	/*
	 * A peer that changes format, as the host driver's stock_format
	 * switch makes it: one switch each time, counted in its direction.
	 */
	sim_init(&s, X8H7X_FORMAT_S, lag);
	sim_run(&s, PEER_P, RUN_EXCHANGES / 4u);
	sim_run(&s, PEER_S, RUN_EXCHANGES / 4u);
	CHECK(s.last_switch_k == RUN_EXCHANGES / 4u + first_new,
	      "a peer that changes to S is followed after one run, as from boot");
	sim_run(&s, PEER_P, RUN_EXCHANGES / 4u);
	CHECK(s.last_switch_k == RUN_EXCHANGES / 2u + first_new,
	      "and back to P after one run");
	CHECK(s.x.stats.to_project == 2u && s.x.stats.to_stock == 1u &&
	      s.a.format == X8H7X_FORMAT_P,
	      "a peer toggled P, S, P is followed with exactly one switch per change");

	/*
	 * SPORADIC ERRORS ARE NOT A FORMAT CHANGE. One exchange in four
	 * fails its check; each valid exchange between them ends the run, so
	 * the format holds.
	 */
	sim_init(&s, X8H7X_FORMAT_P, lag);
	noise_state = 0x1B873593u;
	sim_run(&s, PEER_P_LOSSY, RUN_EXCHANGES);
	CHECK(switches(&s) == 0u && s.a.format == X8H7X_FORMAT_P,
	      "a project peer with one bad exchange in four keeps format P");

	/*
	 * NOISE: neither format validates, so the hunt oscillates. It must
	 * keep arming every exchange, deliver nothing, alternate, and switch
	 * no faster than one run per format.
	 */
	sim_init(&s, X8H7X_FORMAT_S, lag);
	noise_state = 0x2545F491u;
	sim_run(&s, PEER_NOISE, RUN_EXCHANGES);
	CHECK(s.valid == 0u, "noise delivers nothing");
	CHECK(s.armed == RUN_EXCHANGES,
	      "every exchange is armed again, so the oscillation never stalls the link");
	CHECK(s.x.stats.reverts == 0u,
	      "and it is never mistaken for a length failure");
	CHECK(s.x.stats.to_project >= s.x.stats.to_stock &&
	      s.x.stats.to_project - s.x.stats.to_stock <= 1u,
	      "the switches alternate");
	/*
	 * ONE SWITCH PER RUN OF THE LIMIT, WHATEVER THE LAG. The run counts
	 * judgments, not exchanges in one format: each run is the exchanges
	 * carried over from the last format plus the rest from this one, so
	 * a switch follows every limit's worth of failures. 249 switches in
	 * 2000 exchanges at every lag that settles.
	 */
	CHECK(switches(&s) * X8H7X_IDLE_LIMIT <= RUN_EXCHANGES &&
	      switches(&s) * X8H7X_IDLE_LIMIT + first_new + X8H7X_IDLE_LIMIT
	      >= RUN_EXCHANGES,
	      "noise switches the format once per run of the limit");

	/* And it recovers: noise, then a peer in either format. */
	sim_run(&s, PEER_P, RUN_EXCHANGES / 4u);
	{
		uint32_t settled = switches(&s);

		sim_run(&s, PEER_P, RUN_EXCHANGES);
		CHECK(s.a.format == X8H7X_FORMAT_P && switches(&s) == settled,
		      "after noise, a project peer settles format P and it holds");
	}
	sim_run(&s, PEER_NOISE, RUN_EXCHANGES / 4u);
	sim_run(&s, PEER_S, RUN_EXCHANGES / 4u);
	{
		uint32_t settled = switches(&s);

		sim_run(&s, PEER_S, RUN_EXCHANGES);
		CHECK(s.a.format == X8H7X_FORMAT_S && switches(&s) == settled,
		      "after noise, a stock peer settles format S and it holds");
	}
}

int x8h7_hunt_selftest(void)
{
	uint8_t check[9] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
	uint32_t lag;

	fails = 0;
	x8h7_hunt_selftest_failed_case = NULL;
	noise_state = 0x9E3779B9u;
	crc_table_init();

	/* The check, pinned to its published value before it judges. */
	CHECK(crc_mpeg2(0xFFFFFFFFu, check, sizeof(check)) == 0x0376E6E7u,
	      "CRC-32/MPEG-2 over \"123456789\" is 0376E6E7");
	CHECK(WIRE_WORDS == X8H7X_EXCHANGE_FALLBACK,
	      "the hunt runs at the fallback length, 64 words");

	cross_judgments();

	/*
	 * Every lag up to the deepest ring the exchange machine accepts. The
	 * hunt settles while the lag plus one is under the run limit, so 0 to
	 * 6, and is shown not to at 7 and 8.
	 */
	for (lag = 0; lag <= X8H7X_RX_DEPTH_MAX; lag++) {
		hunt_at_lag(lag);
	}

	/*
	 * THE FIRMWARE STAYS INSIDE THAT. The thread cannot fall further
	 * behind than the ring is deep, and `rx_carve_plan` in
	 * m7/src/x8h7_slave_priv.h carves at most X8H7X_RX_DEPTH_WANT slots.
	 * Raising that, or lowering the run limit, until the two meet would
	 * let a slow thread abandon a format the peer is speaking.
	 */
	CHECK(X8H7X_RX_DEPTH_WANT + 1u < X8H7X_IDLE_LIMIT,
	      "the deepest ring the firmware carves cannot lag the hunt out of settling");

	return fails;
}
