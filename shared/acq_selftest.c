/*
 * acq selftest - one case per invariant, and the refusals are the point.
 *
 * SPDX-License-Identifier: MIT
 *
 * The four invariants in acq.h are each checked by a case that FAILS if the
 * obvious shortcut were taken instead:
 *
 *   1  measured interval     a block closed over a span different from the
 *                            nominal one must report the real span
 *   2  represented, not      a reconstructed set must still occupy its
 *      skipped              position, and be flagged
 *   3  rejected, not scaled  an implausible span must be refused AND its
 *                            time must appear in the gap total
 *   4  producer never waits  a put over an unread block must succeed and
 *                            count the loss
 *
 * Plus the one that protects the decoder: a block arriving from a different
 * version must not be able to make this build index past its own arrays.
 */

#include "acq.h"

#include <string.h>

const char *acq_selftest_failed_case = NULL;

#define CHECK(cond, name)                                      \
	do {                                                   \
		if (!(cond)) {                                 \
			if (acq_selftest_failed_case == NULL) { \
				acq_selftest_failed_case = (name); \
			}                                      \
			fails++;                               \
		}                                              \
	} while (0)

int acq_selftest(void)
{
	static struct acq_block b;
	static struct acq_block c;
	static struct acq_slot slot;
	static uint8_t wire[2048];
	struct acq_stats stats;
	struct acq_limits limits;
	struct acq_synth_cfg cfg;
	struct acq_source src;
	int32_t vals[ACQ_MAX_CHANNELS];
	size_t n;
	uint16_t i;
	int rc;
	int filled_seen;
	int fails = 0;

	acq_selftest_failed_case = NULL;

	memset(&stats, 0, sizeof(stats));
	limits.min_interval_us = 1000u;      /* 1 ms */
	limits.max_interval_us = 100000u;    /* 100 ms */

	/* ---- a block is built and closed ------------------------------- */
	CHECK(acq_begin(&b, 1000000u, 4u) == ACQ_OK, "begin accepts four channels");
	CHECK(acq_begin(&b, 0u, 0u) == ACQ_E_ARG, "MUST REFUSE zero channels");
	CHECK(acq_begin(&b, 0u, ACQ_MAX_CHANNELS + 1u) == ACQ_E_ARG,
	      "MUST REFUSE more channels than it can hold");

	acq_begin(&b, 1000000u, 2u);
	vals[0] = 100;
	vals[1] = -100;
	for (i = 0; i < 10u; i++) {
		CHECK(acq_push(&b, vals, ACQ_F_GOOD) == ACQ_OK, "push accepts a set");
	}
	CHECK(b.sets == 10u, "ten sets were held");

	/* MUST REFUSE: past capacity. Silently dropping would make a short
	 * block look like a complete one. */
	acq_begin(&b, 0u, 1u);
	for (i = 0; i < ACQ_MAX_SETS; i++) {
		acq_push(&b, vals, ACQ_F_GOOD);
	}
	CHECK(acq_push(&b, vals, ACQ_F_GOOD) == ACQ_E_FULL,
	      "MUST REFUSE a set past capacity");

	/* MUST REFUSE: past the SAMPLE bound, which binds before the set
	 * bound once a block is wide. Eight channels hold 24 sets; the 25th
	 * would make a block that no frame can carry. */
	CHECK(acq_begin(&b, 0u, ACQ_MAX_CHANNELS) == ACQ_OK,
	      "begin accepts the widest block");
	for (i = 0; i < ACQ_SETS_FOR(ACQ_MAX_CHANNELS); i++) {
		CHECK(acq_push(&b, vals, ACQ_F_GOOD) == ACQ_OK,
		      "a wide block takes every set its samples allow");
	}
	CHECK(acq_push(&b, vals, ACQ_F_GOOD) == ACQ_E_FULL,
	      "MUST REFUSE a set past the sample bound");
	CHECK(acq_encode(&b, wire, sizeof(wire), &n) == ACQ_OK && n <= 1016u,
	      "the widest full block still fits one frame payload");
	CHECK(acq_decode(&c, wire, n) == ACQ_OK && c.sets == b.sets &&
	      c.channels == ACQ_MAX_CHANNELS,
	      "the widest full block round trips");
	/* A header claiming more samples than the bound, with bytes enough
	 * behind it, must be refused before anything is indexed. */
	wire[12] = (uint8_t)(ACQ_SETS_FOR(ACQ_MAX_CHANNELS) + 1u);
	wire[13] = 0u;
	CHECK(acq_decode(&c, wire, sizeof(wire)) == ACQ_E_ARG,
	      "MUST REFUSE a received block past the sample bound");

	/* ---- INVARIANT 1: the interval is measured, not nominal -------- */
	/* The block is built as if 48 sets at 250 us (12 ms nominal), but
	 * closed over 13 ms. It must report 13, not 12. */
	acq_begin(&b, 1000000u, 1u);
	for (i = 0; i < 48u; i++) {
		acq_push(&b, vals, ACQ_F_GOOD);
	}
	rc = acq_close(&b, 1000000u + 13000u, &limits, &stats);
	CHECK(rc == ACQ_OK, "a plausible block closes");
	CHECK(b.interval_us == 13000u,
	      "INVARIANT 1: the block reports the MEASURED span, not the nominal one");
	CHECK(stats.blocks == 1u, "a closed block is counted");

	/* ---- INVARIANT 3: implausible spans are refused, not scaled ---- */
	memset(&stats, 0, sizeof(stats));
	acq_begin(&b, 1000000u, 1u);
	acq_push(&b, vals, ACQ_F_GOOD);
	rc = acq_close(&b, 1000000u + 500000u, &limits, &stats);  /* 500 ms */
	CHECK(rc == ACQ_E_INTERVAL,
	      "INVARIANT 3: MUST REFUSE a span past the upper bound");
	CHECK(b.interval_us == 0u,
	      "a refused block reports a zero interval, so a consumer dividing "
	      "by it gets an obvious error rather than a plausible rate");
	CHECK(stats.rejected == 1u, "a refusal is counted");
	CHECK(stats.gap_us == 500000u,
	      "INVARIANT 3: the refused time appears in the gap total");
	CHECK(stats.blocks == 0u, "a refused block is not counted as a block");

	/* too short, too */
	memset(&stats, 0, sizeof(stats));
	acq_begin(&b, 0u, 1u);
	acq_push(&b, vals, ACQ_F_GOOD);
	CHECK(acq_close(&b, 10u, &limits, &stats) == ACQ_E_INTERVAL,
	      "MUST REFUSE a span below the lower bound");
	CHECK(stats.gap_us == 10u, "the short refused time is also a gap");

	/* MUST REFUSE: time running backwards is not a small span */
	memset(&stats, 0, sizeof(stats));
	acq_begin(&b, 1000000u, 1u);
	acq_push(&b, vals, ACQ_F_GOOD);
	CHECK(acq_close(&b, 999999u, &limits, &stats) == ACQ_E_INTERVAL,
	      "MUST REFUSE a block whose end precedes its start");

	/* ---- the wire, round trip -------------------------------------- */
	acq_begin(&b, 0x1122334455667788u, 4u);
	for (i = 0; i < 48u; i++) {
		vals[0] = (int32_t)i;
		vals[1] = -(int32_t)i;
		vals[2] = (int32_t)i * 1000;
		vals[3] = -2147483647 + (int32_t)i;   /* near the negative rail */
		acq_push(&b, vals, (i == 7u) ? ACQ_F_FILLED : ACQ_F_GOOD);
	}
	acq_close(&b, 0x1122334455667788u + 12000u, &limits, &stats);

	CHECK(acq_encoded_size(&b) == 16u + 48u * 4u * 4u + 48u,
	      "the encoded size is header plus samples plus flags");
	CHECK(acq_encoded_size(&b) <= 1016u,
	      "a full block fits one frame payload, which is why 48 was chosen");
	CHECK(acq_encode(&b, wire, sizeof(wire), &n) == ACQ_OK, "a block encodes");
	CHECK(acq_decode(&c, wire, n) == ACQ_OK, "and decodes");
	CHECK(c.t_start_us == b.t_start_us, "the 64-bit timestamp survives");
	CHECK(c.interval_us == b.interval_us, "the measured interval survives");
	CHECK(c.sets == b.sets && c.channels == b.channels, "the geometry survives");
	CHECK(memcmp(c.sample, b.sample, sizeof(int32_t) * 48u * 4u) == 0,
	      "every sample survives, including negative ones");
	CHECK(memcmp(c.flag, b.flag, 48u) == 0, "every provenance flag survives");

	/* MUST REFUSE: a buffer too small, rather than a partial block */
	CHECK(acq_encode(&b, wire, 8u, &n) == ACQ_E_NO_ROOM,
	      "MUST REFUSE to encode into a buffer that cannot hold the block");

	/* ---- the decoder must not trust the counts it is given --------- */
	/* A block from a different version could claim more than this build
	 * can hold. Trusting it would index past the arrays. */
	acq_encode(&b, wire, sizeof(wire), &n);
	wire[12] = 0xFFu;    /* sets = 65535 */
	wire[13] = 0xFFu;
	CHECK(acq_decode(&c, wire, n) == ACQ_E_ARG,
	      "MUST REFUSE a set count larger than this build can hold");

	acq_encode(&b, wire, sizeof(wire), &n);
	wire[14] = 99u;      /* channels = 99 */
	CHECK(acq_decode(&c, wire, n) == ACQ_E_ARG,
	      "MUST REFUSE a channel count larger than this build can hold");

	acq_encode(&b, wire, sizeof(wire), &n);
	CHECK(acq_decode(&c, wire, n - 1u) == ACQ_E_ARG,
	      "MUST REFUSE a block shorter than its own header claims");
	CHECK(acq_decode(&c, wire, 4u) == ACQ_E_ARG,
	      "MUST REFUSE a buffer too short to hold even a header");

	/* ---- INVARIANT 4: the producer never waits --------------------- */
	acq_slot_init(&slot);
	CHECK(acq_slot_take(&slot, &c) == 0, "an empty slot yields nothing");

	acq_begin(&b, 0u, 1u);
	acq_push(&b, vals, ACQ_F_GOOD);
	acq_slot_put(&slot, &b);
	CHECK(slot.overwritten == 0u, "the first put overwrites nothing");

	/* Put again without taking. This MUST succeed: if it blocked, the
	 * thread reading the converter would stop, the converter's buffer
	 * would overrun, and samples would be lost at the source with every
	 * timestamp after them shifted. */
	acq_slot_put(&slot, &b);
	CHECK(slot.overwritten == 1u,
	      "INVARIANT 4: a put over an unread block succeeds and counts the loss");
	acq_slot_put(&slot, &b);
	CHECK(slot.overwritten == 2u, "and keeps counting");

	CHECK(acq_slot_take(&slot, &c) == 1, "a full slot yields its block");
	CHECK(acq_slot_take(&slot, &c) == 0, "and is empty afterwards");

	/* ---- INVARIANT 2: the synthetic source represents gaps --------- */
	memset(&cfg, 0, sizeof(cfg));
	cfg.channels = 4u;
	cfg.sets_per_block = 48u;
	cfg.period_sets = 64u;
	cfg.amplitude = 1000000;
	cfg.fill_every = 16u;
	cfg.set_interval_us = 250u;

	src = acq_synth_source(&cfg);
	CHECK(src.start != NULL && src.fill != NULL, "the source is wired up");
	CHECK(src.start(src.ctx) == ACQ_OK, "the source starts");

	rc = src.fill(src.ctx, &b, 2000000u);
	CHECK(rc == 48, "the source fills a whole block");
	CHECK(b.channels == 4u, "with the configured channel count");

	filled_seen = 0;
	for (i = 0; i < b.sets; i++) {
		if ((b.flag[i] & ACQ_F_FILLED) != 0u) {
			filled_seen++;
		}
	}
	CHECK(filled_seen > 0,
	      "INVARIANT 2: a reconstructed set is present and flagged, so the "
	      "awkward path runs on every pass rather than only when something breaks");
	CHECK(b.sets == 48u,
	      "INVARIANT 2: a reconstructed set still OCCUPIES its position - the "
	      "block is full length, so consecutive samples stay consecutive in time");

	/* the counters see the filled sets when the block closes */
	memset(&stats, 0, sizeof(stats));
	acq_close(&b, 2000000u + 48u * 250u, &limits, &stats);
	CHECK(stats.filled_sets == (uint32_t)filled_seen,
	      "the filled sets are counted at close");

	/* the triangle is a known signal, so its range can be asserted */
	{
		int32_t lo = 2147483647;
		int32_t hi = -2147483648;
		size_t k;

		for (k = 0; k < (size_t)b.sets; k++) {
			int32_t v = b.sample[k * b.channels];

			if (v < lo) {
				lo = v;
			}
			if (v > hi) {
				hi = v;
			}
		}
		CHECK(hi <= cfg.amplitude && lo >= -cfg.amplitude,
		      "the synthetic signal stays inside its stated amplitude");
	}

	return fails;
}
