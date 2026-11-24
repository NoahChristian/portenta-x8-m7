/*
 * x8h7_phase selftest.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE CASES THAT MATTER ARE THE ONES THAT BROKE REAL FIRMWARE. Each of the
 * first three corresponds to a design that was flashed to a board and failed,
 * and the point of this file is that none of them needed a board to find:
 *
 *   - a phase that ends short must resynchronize, not advance. The design
 *     that could not do this desynchronized permanently after one missed
 *     exchange.
 *   - every arm must start at a known offset. The long-single-transfer design
 *     had no such property and that is exactly why it could not recover.
 *   - a completed exchange must never arm a half-built buffer.
 */

#include "x8h7_phase.h"

const char *x8h7p_selftest_failed_case = NULL;

#define CHECK(cond, name)                                        \
	do {                                                     \
		if (!(cond)) {                                   \
			if (x8h7p_selftest_failed_case == NULL) { \
				x8h7p_selftest_failed_case = (name); \
			}                                        \
			fails++;                                 \
		}                                                \
	} while (0)

int x8h7p_selftest(void)
{
	struct x8h7p p;
	struct x8h7p_arm arm;
	int fails = 0;
	int rc;
	int i;

	x8h7p_selftest_failed_case = NULL;

	/* ---- a clean exchange ------------------------------------------ */
	x8h7p_init(&p, &arm);
	CHECK(arm.offset == 0u && arm.len == X8H7_HDR_BYTES,
	      "starts armed for the header at offset zero");
	CHECK(arm.buf == 0u, "starts on buffer set zero");

	rc = x8h7p_phase_done(&p, X8H7_HDR_BYTES, &arm);
	CHECK(rc == 0, "a header phase alone is not a complete exchange");
	CHECK(arm.offset == X8H7_HDR_BYTES, "the payload is armed past the header");
	CHECK(arm.len == X8H7P_PAYLOAD_BYTES,
	      "the payload length is the constant, not something parsed");

	rc = x8h7p_phase_done(&p, X8H7P_PAYLOAD_BYTES, &arm);
	CHECK(rc == 1, "both phases together complete an exchange");
	CHECK(p.stats.exchanges == 1u, "and it is counted");
	CHECK(arm.offset == 0u && arm.len == X8H7_HDR_BYTES,
	      "and the next header is armed at offset zero again");

	/* ---- MUST RESYNC: a header phase that ends short --------------- */
	x8h7p_init(&p, &arm);
	rc = x8h7p_phase_done(&p, 3u, &arm);   /* three of four bytes */
	CHECK(rc == 0, "a short header completes nothing");
	CHECK(arm.offset == 0u && arm.len == X8H7_HDR_BYTES,
	      "MUST RESYNC to the header at offset zero after a short header");
	CHECK(p.stats.short_header == 1u, "the short header is counted");
	CHECK(p.stats.resyncs == 1u, "and counted as a resynchronization");

	/*
	 * THREE OF FOUR BYTES IS NOT A HYPOTHETICAL. It is what the hardware
	 * reported when a real image armed too late: TSIZE 4, CTSIZE 1. The
	 * firmware then waited forever. This asserts it recovers instead.
	 */
	rc = x8h7p_phase_done(&p, X8H7_HDR_BYTES, &arm);
	CHECK(rc == 0 && arm.len == X8H7P_PAYLOAD_BYTES,
	      "and the next full header proceeds to the payload normally");

	/* ---- MUST RESYNC: a payload phase that ends short -------------- */
	x8h7p_init(&p, &arm);
	x8h7p_phase_done(&p, X8H7_HDR_BYTES, &arm);
	rc = x8h7p_phase_done(&p, X8H7_HDR_BYTES, &arm);  /* another header */
	CHECK(rc == 1, "a short payload still ends the exchange");
	CHECK(p.stats.short_payload == 1u, "the short payload is counted");
	CHECK(arm.offset == 0u,
	      "MUST RESYNC to offset zero after a short payload");

	/* ---- the buffer swap, which is the whole point of doubling ----- */
	x8h7p_init(&p, &arm);
	CHECK(x8h7p_build_target(&p) == 1u,
	      "the build target is the set that is not being clocked");

	x8h7p_phase_done(&p, X8H7_HDR_BYTES, &arm);
	x8h7p_buffer_ready(&p);                 /* the thread finished in time */
	x8h7p_phase_done(&p, X8H7P_PAYLOAD_BYTES, &arm);
	CHECK(arm.buf == 1u, "a ready buffer is swapped in on completion");
	CHECK(x8h7p_build_target(&p) == 0u, "and the build target follows it");
	CHECK(p.stats.overruns == 0u, "a timely build is not an overrun");

	/* ---- MUST NOT ARM A HALF-BUILT BUFFER -------------------------- */
	x8h7p_init(&p, &arm);
	x8h7p_phase_done(&p, X8H7_HDR_BYTES, &arm);
	/* no x8h7p_buffer_ready() - the thread did not finish */
	x8h7p_phase_done(&p, X8H7P_PAYLOAD_BYTES, &arm);
	CHECK(arm.buf == 0u,
	      "MUST re-arm the SAME buffer when the next one is not built");
	CHECK(p.stats.overruns == 1u, "and record it as an overrun");

	/*
	 * The far end receiving a repeat is harmless; receiving a superframe
	 * whose header and body disagree is not, and nothing in this protocol
	 * could detect it - the only checksum covers the length.
	 */

	/* ---- it never wanders off the two known offsets ---------------- */
	x8h7p_init(&p, &arm);
	for (i = 0; i < 200; i++) {
		/* A deliberately ragged controller: full phases, short
		 * phases, zero-length phases, in a repeating pattern. */
		uint16_t moved;

		switch (i % 5) {
		case 0: moved = X8H7_HDR_BYTES; break;
		case 1: moved = X8H7P_PAYLOAD_BYTES; break;
		case 2: moved = 0u; break;
		case 3: moved = 1u; break;
		default: moved = X8H7_HDR_BYTES; break;
		}

		x8h7p_phase_done(&p, moved, &arm);

		if (!((arm.offset == 0u && arm.len == X8H7_HDR_BYTES) ||
		      (arm.offset == X8H7_HDR_BYTES &&
		       arm.len == X8H7P_PAYLOAD_BYTES))) {
			CHECK(0, "MUST only ever arm one of the two known phases");
			break;
		}
		if (arm.buf > 1u) {
			CHECK(0, "MUST only ever name buffer set 0 or 1");
			break;
		}
	}

	/* ---- the arm never exceeds the buffer -------------------------- */
	CHECK((uint32_t)arm.offset + arm.len <= X8H7P_EXCHANGE_BYTES,
	      "an arm never runs past the end of a buffer");

	/* ---- null arguments are refused, not dereferenced -------------- */
	CHECK(x8h7p_phase_done(NULL, 4u, &arm) == 0, "MUST REJECT a null state");
	CHECK(x8h7p_phase_done(&p, 4u, NULL) == 0, "MUST REJECT a null arm");

	return fails;
}
