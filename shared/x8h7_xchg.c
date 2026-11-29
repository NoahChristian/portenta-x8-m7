/*
 * x8h7_xchg - single-phase exchange state machine.
 *
 * SPDX-License-Identifier: MIT
 *
 * The reasoning is in x8h7_xchg.h. This file is the decisions and nothing
 * else: no registers, no direct memory access, no hardware of any kind, so
 * every path below is reachable from a selftest on a host.
 */

#include "x8h7_xchg.h"

const char *x8h7x_selftest_failed_case;

static void arm_active(const struct x8h7x *x, struct x8h7x_arm *arm)
{
	arm->offset = 0u;
	arm->len = X8H7X_EXCHANGE_BYTES;
	arm->buf = x->active;
}

void x8h7x_init(struct x8h7x *x, struct x8h7x_arm *arm)
{
	if (x == NULL) {
		return;
	}

	x->active = 0u;
	x->ready = 0u;
	x->stats.exchanges = 0u;
	x->stats.short_exchanges = 0u;
	x->stats.overruns = 0u;

	if (arm != NULL) {
		arm_active(x, arm);
	}
}

int x8h7x_exchange_done(struct x8h7x *x, uint16_t moved, struct x8h7x_arm *arm)
{
	if (x == NULL || arm == NULL) {
		return 0;
	}

	if (moved != (uint16_t)X8H7X_EXCHANGE_BYTES) {
		/*
		 * Short. The controller released slave-select before the
		 * agreed length, so whatever arrived is a fragment and the
		 * outgoing superframe did not all go out. Nothing is handed
		 * up; the same buffer is re-armed so the next falling edge
		 * finds the peripheral ready.
		 */
		x->stats.short_exchanges++;
		arm_active(x, arm);
		return 0;
	}

	x->stats.exchanges++;

	if (x->ready) {
		/* The other set holds a built superframe: swap to it. */
		x->active = (uint8_t)(x->active ^ 1u);
		x->ready = 0u;
	} else {
		/*
		 * Nothing new to send. The same buffer is re-armed rather
		 * than a half-built one being clocked - see the note in the
		 * header about the duplicate that implies.
		 */
		x->stats.overruns++;
	}

	arm_active(x, arm);
	return 1;
}

void x8h7x_buffer_ready(struct x8h7x *x)
{
	if (x != NULL) {
		x->ready = 1u;
	}
}

uint8_t x8h7x_build_target(const struct x8h7x *x)
{
	if (x == NULL) {
		return 0u;
	}

	return (uint8_t)(x->active ^ 1u);
}

/* ------------------------------------------------------------- selftest */

#define CHECK(cond, name)                                                     \
	do {                                                                  \
		if (!(cond)) {                                                \
			x8h7x_selftest_failed_case = (name);                  \
			return -1;                                            \
		}                                                             \
	} while (0)

int x8h7x_selftest(void)
{
	struct x8h7x x;
	struct x8h7x_arm a;
	int rc;

	x8h7x_selftest_failed_case = NULL;

	/* Starts on set 0, armed for a whole exchange from the beginning. */
	x8h7x_init(&x, &a);
	CHECK(a.buf == 0u, "init arms set 0");
	CHECK(a.offset == 0u, "init arms offset 0");
	CHECK(a.len == X8H7X_EXCHANGE_BYTES, "init arms the full length");
	CHECK(x8h7x_build_target(&x) == 1u, "build into the set not armed");

	/* A full exchange with nothing new built: completes, counts an
	 * overrun, and stays on the same set rather than clocking a
	 * half-built one. This is the case the duplicate note is about. */
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 1, "a full exchange completes");
	CHECK(x.stats.exchanges == 1u, "a completed exchange is counted");
	CHECK(x.stats.overruns == 1u, "no built buffer is an overrun");
	CHECK(a.buf == 0u, "without a built buffer the same set is re-armed");

	/* Declare the other set built, then a full exchange swaps to it. */
	x8h7x_buffer_ready(&x);
	CHECK(x8h7x_build_target(&x) == 1u, "target unchanged until the swap");
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 1, "a full exchange completes after a build");
	CHECK(a.buf == 1u, "the swap arms the built set");
	CHECK(x.stats.overruns == 1u, "a built buffer is not an overrun");
	CHECK(x8h7x_build_target(&x) == 0u, "the target follows the swap");

	/* And back again, so the alternation is not a one-off. */
	x8h7x_buffer_ready(&x);
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 1, "the second swap completes");
	CHECK(a.buf == 0u, "the sets alternate");

	/* A SHORT exchange: not handed up, counted, and the same set re-armed
	 * at full length so the next edge finds the peripheral ready. These
	 * three exist to show the failure path does something rather than
	 * nothing - the two-phase version's bug was reporting a clean
	 * exchange of truncated data. */
	x8h7x_init(&x, &a);
	rc = x8h7x_exchange_done(&x, 3u, &a);
	CHECK(rc == 0, "a short exchange is not handed up");
	CHECK(x.stats.short_exchanges == 1u, "a short exchange is counted");
	CHECK(x.stats.exchanges == 0u, "a short exchange is not a completion");
	CHECK(a.buf == 0u, "a short exchange re-arms the same set");
	CHECK(a.len == X8H7X_EXCHANGE_BYTES, "and at the full length");

	/* Zero bytes is short, not a completion - the case where the
	 * controller asserted and released without clocking. */
	rc = x8h7x_exchange_done(&x, 0u, &a);
	CHECK(rc == 0, "zero bytes is short");
	CHECK(x.stats.short_exchanges == 2u, "zero bytes is counted short");

	/* One byte MORE than agreed cannot happen with a fixed transfer size,
	 * and is treated as short rather than silently accepted, because the
	 * alternative is trusting a length the peripheral contradicts. */
	rc = x8h7x_exchange_done(&x, (uint16_t)(X8H7X_EXCHANGE_BYTES + 1u), &a);
	CHECK(rc == 0, "over-length is not a completion");
	CHECK(x.stats.short_exchanges == 3u, "over-length is counted");

	/* A short exchange must not lose a buffer that was already built. */
	x8h7x_init(&x, &a);
	x8h7x_buffer_ready(&x);
	rc = x8h7x_exchange_done(&x, 10u, &a);
	CHECK(rc == 0, "short with a built buffer is still short");
	CHECK(x.ready == 1u, "a short exchange keeps the built buffer");
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(a.buf == 1u, "and the next full exchange still swaps to it");

	/* Null arguments are survivable, because this runs in an interrupt
	 * and a fault there takes the link with it. */
	CHECK(x8h7x_exchange_done(NULL, X8H7X_EXCHANGE_BYTES, &a) == 0,
	      "a null machine returns 0");
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, NULL) == 0,
	      "a null arm returns 0");
	CHECK(x8h7x_build_target(NULL) == 0u, "a null machine has target 0");

	return 0;
}
