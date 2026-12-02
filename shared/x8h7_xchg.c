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

static void arm_active(struct x8h7x *x, struct x8h7x_arm *arm)
{
	/*
	 * A staged length comes into force HERE and nowhere else. This is the
	 * one instant at which no transfer is in flight, so it is the only
	 * instant at which changing the length cannot make a transfer already
	 * running be judged against a length it was not armed for.
	 */
	if (x->pending_bytes != 0u) {
		if (x->pending_delay != 0u) {
			/*
			 * Not yet. This arming is the one that swaps to the
			 * buffer holding the reply to the command that staged
			 * the length, and that reply has to be clocked at the
			 * length the controller is still using or it will not
			 * be received at all.
			 */
			x->pending_delay--;
		} else {
			x->exchange_bytes = x->pending_bytes;
			x->pending_bytes = 0u;
			x->stats.sizes_taken++;
			/* A new length has not failed yet, so the run that
			 * might have been counting against the old one does
			 * not carry over. */
			x->idle_run = 0u;
		}
	}

	arm->offset = 0u;
	arm->len = x->exchange_bytes;
	arm->tx_buf = x->active;
	arm->rx_buf = x->rx_active;
}

void x8h7x_init(struct x8h7x *x, struct x8h7x_arm *arm)
{
	if (x == NULL) {
		return;
	}

	x->active = 0u;
	/* The incoming set starts where the outgoing one does; they diverge
	 * from the first exchange that is handed up. */
	x->rx_active = 0u;
	x->ready = 0u;
	x->exchange_bytes = (uint16_t)X8H7X_EXCHANGE_BYTES;
	x->pending_bytes = 0u;
	x->pending_delay = 0u;
	x->idle_run = 0u;
	x->stats.exchanges = 0u;
	x->stats.short_exchanges = 0u;
	x->stats.overruns = 0u;
	x->stats.sizes_taken = 0u;
	x->stats.sizes_refused = 0u;
	x->stats.reverts = 0u;

	if (arm != NULL) {
		arm_active(x, arm);
	}
}

int x8h7x_set_exchange(struct x8h7x *x, uint16_t n)
{
	if (x == NULL) {
		return 0;
	}

	/*
	 * The lower bound is the fallback, because a length below it would
	 * leave nowhere to retreat to: the fallback itself would be an
	 * increase, and the two sides would be negotiating upward from a
	 * state they entered by failing.
	 *
	 * The multiple-of-four requirement is the header's: it is four bytes
	 * and the payload region is what remains, so a length that is not a
	 * whole number of words leaves a partial one at the end that neither
	 * side has a field for.
	 */
	if (n < (uint16_t)X8H7X_EXCHANGE_FALLBACK || (n & 3u) != 0u) {
		x->stats.sizes_refused++;
		return 0;
	}

	/*
	 * The upper bound is what the buffers were built for: a longer length
	 * would be armed against memory that was never reserved.
	 *
	 * COMPILED ONLY WHEN IT CAN FAIL. With the maximum at 65535 every
	 * value a 16-bit argument can hold is within it, so the comparison is
	 * unreachable and the compiler says so. Deleting it would leave
	 * nothing here when someone lowers the maximum - which the note beside
	 * it invites, as one line - and silencing the warning would spend the
	 * warning. So the check is kept and compiled when the bound is real.
	 */
#if X8H7X_EXCHANGE_MAX < UINT16_MAX
	if (n > (uint16_t)X8H7X_EXCHANGE_MAX) {
		x->stats.sizes_refused++;
		return 0;
	}
#endif

	/* Already in force and nothing staged: accepted, with nothing to do.
	 * Counted as taken so a caller that commands the current size sees
	 * agreement rather than silence. */
	if (n == x->exchange_bytes && x->pending_bytes == 0u) {
		return 1;
	}

	x->pending_bytes = n;
	/*
	 * One arming of delay, so the reply to this command is clocked at the
	 * length the controller is still using. See `pending_delay`.
	 */
	x->pending_delay = 1u;
	return 1;
}

uint16_t x8h7x_exchange_size(const struct x8h7x *x)
{
	if (x == NULL) {
		return 0u;
	}

	return x->exchange_bytes;
}

void x8h7x_note_valid(struct x8h7x *x)
{
	if (x != NULL) {
		x->idle_run = 0u;
	}
}

int x8h7x_fallback(struct x8h7x *x)
{
	if (x == NULL) {
		return 0;
	}

	x->idle_run = 0u;

	/*
	 * Already at the fallback and still not working: the length is not the
	 * problem, so going there again would do nothing and would count a
	 * revert every time it was asked. The count is meant to say how often
	 * a size change failed, not how long the link has been down.
	 */
	if (x->exchange_bytes == (uint16_t)X8H7X_EXCHANGE_FALLBACK &&
	    x->pending_bytes == 0u) {
		return 0;
	}

	x->pending_bytes = (uint16_t)X8H7X_EXCHANGE_FALLBACK;
	/*
	 * NO DELAY, unlike a commanded length. The delay exists to get a reply
	 * out at the length the controller is still clocking, and there is no
	 * reply here - nothing asked for this. Delaying it would spend one more
	 * exchange at a length already established as not working, and would
	 * let a command staged just beforehand be applied instead.
	 */
	x->pending_delay = 0u;
	x->stats.reverts++;
	return 1;
}

int x8h7x_note_invalid(struct x8h7x *x)
{
	if (x == NULL) {
		return 0;
	}

	x->idle_run++;
	if (x->idle_run < (uint16_t)X8H7X_IDLE_LIMIT) {
		return 0;
	}

	/* The run is reset inside the fallback, so a refused one does not
	 * leave the counter at the limit and revert on the next exchange. */
	return x8h7x_fallback(x);
}

void x8h7x_rearm(struct x8h7x *x, struct x8h7x_arm *arm)
{
	if (x == NULL || arm == NULL) {
		return;
	}

	arm_active(x, arm);
}

int x8h7x_exchange_done(struct x8h7x *x, uint16_t moved, struct x8h7x_arm *arm)
{
	if (x == NULL || arm == NULL) {
		return 0;
	}

	/*
	 * Judged against the length in force, which is the length this
	 * transfer was armed at - NOT against a staged one, and not against
	 * the compile-time default.
	 *
	 * The staged length cannot apply here: a command that arrived while
	 * this transfer was in flight has not been armed yet, so comparing
	 * `moved` against it would count a transfer that moved exactly what
	 * it was told to as short, and the idle run that follows would drive
	 * a working link to the fallback. The staging in `arm_active` exists
	 * to keep those two lengths apart.
	 */
	if (moved != x->exchange_bytes) {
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

	/*
	 * THE INCOMING SET FLIPS HERE, OUTSIDE THAT DECISION, and putting it
	 * inside was the defect.
	 *
	 * This return hands the finished exchange to the thread, so from this
	 * instant the thread owns the buffer that was just filled. The next
	 * transfer must fill the other one. While the flip lived in the
	 * `ready` branch above, an exchange with nothing new to send left both
	 * indices alone and the receive engine was re-armed into the buffer
	 * the thread had just been handed - the hardware writing one end of a
	 * buffer while the parser read the other.
	 *
	 * It could not be seen in a passing run. `overruns` counts exactly the
	 * exchanges where it happened, and the check field would not catch it
	 * either, because the field is computed over the bytes the engine
	 * delivered and the corruption arrives after that.
	 */
	x->rx_active = (uint8_t)(x->rx_active ^ 1u);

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
	CHECK(a.tx_buf == 0u, "init arms set 0");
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
	CHECK(a.tx_buf == 0u, "without a built buffer the same set is re-armed");
	/*
	 * ==================================================================
	 * AND THE RECEIVE SET MOVES ANYWAY. This is the case the split
	 * exists for, and it is the one no earlier check could fail.
	 * ==================================================================
	 *
	 * The exchange above was handed up, so the thread now owns the buffer
	 * that was just filled. The outgoing set correctly stayed at 0 for
	 * want of anything new to send. While one index served both, that
	 * decision re-armed the receive engine into set 0 as well - the
	 * buffer the thread had been handed - so the hardware wrote it while
	 * the parser read it. Every assertion above passes either way, which
	 * is why this had to be written as its own case.
	 */
	CHECK(a.rx_buf == 1u,
	      "the receive set moves off the buffer just handed up, even with "
	      "nothing new to send");
	CHECK(a.rx_buf != a.tx_buf,
	      "so the two engines are on different sets");

	/* Declare the other set built, then a full exchange swaps to it. */
	x8h7x_buffer_ready(&x);
	CHECK(x8h7x_build_target(&x) == 1u, "target unchanged until the swap");
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 1, "a full exchange completes after a build");
	CHECK(a.tx_buf == 1u, "the swap arms the built set");
	CHECK(x.stats.overruns == 1u, "a built buffer is not an overrun");
	CHECK(x8h7x_build_target(&x) == 0u, "the target follows the swap");

	/* And back again, so the alternation is not a one-off. */
	x8h7x_buffer_ready(&x);
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 1, "the second swap completes");
	CHECK(a.tx_buf == 0u, "the sets alternate");
	/* Three exchanges have been handed up, so the receive set has flipped
	 * three times from 0: it must be back on 1, and it must have got
	 * there independently of the outgoing side, which spent one of those
	 * three exchanges not moving at all. */
	CHECK(a.rx_buf == 1u,
	      "the receive set has flipped once per handed-up exchange");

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
	CHECK(a.tx_buf == 0u, "a short exchange re-arms the same set");
	CHECK(a.len == X8H7X_EXCHANGE_BYTES, "and at the full length");
	/* AND THE RECEIVE SET MUST NOT MOVE HERE. Nothing was handed up, so
	 * no thread owns a buffer, and flipping would strand the partial
	 * bytes in a set nothing is going to read or overwrite next. */
	CHECK(a.rx_buf == 0u,
	      "a short exchange leaves the receive set alone, because nothing "
	      "was handed up");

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
	CHECK(a.tx_buf == 1u, "and the next full exchange still swaps to it");

	/* ------------------------------------------- a negotiated length */

	/* The default is in force from the start, so a build that never
	 * negotiates behaves exactly as it did before this was added. */
	x8h7x_init(&x, &a);
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_BYTES,
	      "the default length is in force after init");

	/* A commanded length is STAGED, not applied. This is the property the
	 * two fields exist for: a transfer armed at the old length is still
	 * in flight when the command arrives, and it has to be judged against
	 * the length it was armed at. */
	CHECK(x8h7x_set_exchange(&x, 2048u) == 1, "a valid length is accepted");
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_BYTES,
	      "a commanded length does not take effect immediately");
	CHECK(x.stats.sizes_taken == 0u, "nor is it counted before it is armed");

	/* The in-flight transfer still completes against the OLD length. Had
	 * the command applied at once this would be counted short, and eight
	 * of those would revert a link that is working. */
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 1, "the in-flight transfer completes at the old length");
	CHECK(x.stats.short_exchanges == 0u, "and is not counted short");

	/*
	 * AND THE ARMING AFTER IT IS STILL THE OLD LENGTH, which is the whole
	 * point of the delay. This is the arming that swaps to the buffer
	 * holding the reply to the command, so the reply has to go out at the
	 * length the controller is still clocking. Applying here would send it
	 * at a length nothing is listening at, and the acceptance the operator
	 * was told to wait for would never arrive.
	 */
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_BYTES,
	      "one arming of delay keeps the old length for the reply");
	CHECK(a.len == X8H7X_EXCHANGE_BYTES, "so the reply is armed at the old length");
	CHECK(x.stats.sizes_taken == 0u, "and nothing is counted taken yet");

	/* The arming after THAT applies it, the reply having been clocked. */
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 1, "the reply exchange completes at the old length");
	CHECK(x8h7x_exchange_size(&x) == 2048u, "the new length is now in force");
	CHECK(a.len == 2048u, "and the arming uses it");
	CHECK(x.stats.sizes_taken == 1u, "taking a length is counted once");

	/* Now the old length is what counts short, which is the other half of
	 * the comparison following the length in force. */
	rc = x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(rc == 0, "the old length is short once the new one is in force");
	rc = x8h7x_exchange_done(&x, 2048u, &a);
	CHECK(rc == 1, "and the new length completes");

	/* REFUSED, NOT CLAMPED - and each refusal leaves the length in force
	 * untouched, so a bad command cannot take the link down. */
	x8h7x_init(&x, &a);
	CHECK(x8h7x_set_exchange(&x, 128u) == 0, "below the fallback is refused");
	CHECK(x8h7x_set_exchange(&x, 65535u) == 0, "a non-multiple of four is refused");
	CHECK(x8h7x_set_exchange(&x, 1022u) == 0, "1022 is refused: not a multiple of four");
	CHECK(x.stats.sizes_refused == 3u, "each refusal is counted");
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_BYTES,
	      "a refused command leaves the length in force alone");
	CHECK(x.pending_bytes == 0u, "and stages nothing");

	/* The two ends of the permitted range are accepted, so the bounds are
	 * tested from inside as well as outside. */
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_FALLBACK) == 1,
	      "the fallback itself is a valid length");
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_MAX) == 1,
	      "the maximum itself is a valid length");

	/*
	 * THE UPPER BOUND HAS NO CASE HERE, and that is a statement about the
	 * bound rather than an omission. With the maximum at the 16-bit
	 * ceiling rounded down to a whole word, the only values a 16-bit
	 * argument can hold above it are 65533, 65534 and 65535 - none of them
	 * a multiple of four, so each is refused by the alignment test before
	 * the bound is reached. The check exists for a build that lowers the
	 * maximum, where it becomes both reachable and necessary; it is not
	 * claimed to be tested here.
	 */

	/* THE FALLBACK, which is the whole reason a lost command is survivable.
	 * Below the limit nothing happens - a successful size change costs a
	 * few mismatched exchanges and must not be mistaken for a dead link. */
	x8h7x_init(&x, &a);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command a larger length");
	(void)x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	(void)x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(x8h7x_exchange_size(&x) == 4096u,
	      "which comes into force two armings later");

	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT - 1u; i++) {
		CHECK(x8h7x_note_invalid(&x) == 0, "below the limit does not revert");
	}
	CHECK(x8h7x_exchange_size(&x) == 4096u, "and the length is unchanged");

	/* One more reaches the limit: the fallback is staged and counted. */
	CHECK(x8h7x_note_invalid(&x) == 1, "the limit reverts, and says so once");
	CHECK(x.stats.reverts == 1u, "a revert is counted");
	CHECK(x.pending_bytes == X8H7X_EXCHANGE_FALLBACK, "the fallback is staged");
	/*
	 * ONE arming, not two: a fallback is not delayed the way a commanded
	 * length is. There is no reply to protect, and a second exchange at a
	 * length already shown not to work buys nothing.
	 */
	(void)x8h7x_exchange_done(&x, 4096u, &a);
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_FALLBACK,
	      "a fallback is in force after ONE arming");
	CHECK(a.len == X8H7X_EXCHANGE_FALLBACK, "which is what gets armed");

	/* A fallback overrides a command staged just before it, rather than
	 * being applied after it. Otherwise a revert would be followed
	 * immediately by a return to the length that was failing. */
	x8h7x_init(&x, &a);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "stage a command");
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT; i++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(x.pending_bytes == X8H7X_EXCHANGE_FALLBACK,
	      "the fallback replaces the staged command");
	(void)x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_FALLBACK,
	      "and it is the fallback that comes into force");

	/* x8h7x_rearm applies a staged length with no exchange having
	 * completed, which is what the stall path needs: in a stall no
	 * completion is coming, so nothing would otherwise ever apply the
	 * fallback. */
	x8h7x_init(&x, &a);
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT; i++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(x.pending_bytes == X8H7X_EXCHANGE_FALLBACK, "fallback staged");
	x8h7x_rearm(&x, &a);
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_FALLBACK,
	      "rearm applies it without a completion");
	CHECK(a.len == X8H7X_EXCHANGE_FALLBACK, "and arms it");
	CHECK(a.offset == 0u, "from the start of the buffer");
	x8h7x_rearm(NULL, &a);
	x8h7x_rearm(&x, NULL);

	/* A valid exchange resets the run, so an occasional bad one never
	 * accumulates into a revert across a long clean period. */
	x8h7x_init(&x, &a);
	(void)x8h7x_note_invalid(&x);
	(void)x8h7x_note_invalid(&x);
	x8h7x_note_valid(&x);
	CHECK(x.idle_run == 0u, "a valid exchange clears the run");
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT - 1u; i++) {
		CHECK(x8h7x_note_invalid(&x) == 0,
		      "so the earlier bad ones do not count toward the limit");
	}

	/* Already at the fallback and still seeing nothing: the length is not
	 * the problem, so no further reverts are counted. Without this the
	 * count would measure how long the link has been down rather than how
	 * often a size change failed. */
	x8h7x_init(&x, &a);
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_FALLBACK) == 1,
	      "sit at the fallback");
	(void)x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	(void)x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, &a);
	CHECK(x8h7x_exchange_size(&x) == X8H7X_EXCHANGE_FALLBACK, "in force");
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT * 3u; i++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(x.stats.reverts == 0u,
	      "a dead link at the fallback counts no reverts");

	/* Commanding the length already in force is agreement, not a change:
	 * accepted, nothing staged, and no revert hiding behind it. */
	x8h7x_init(&x, &a);
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_BYTES) == 1,
	      "the current length is accepted");
	CHECK(x.pending_bytes == 0u, "and stages nothing");

	CHECK(x8h7x_set_exchange(NULL, 1024u) == 0, "a null machine refuses");
	CHECK(x8h7x_exchange_size(NULL) == 0u, "a null machine has no length");
	CHECK(x8h7x_note_invalid(NULL) == 0, "a null machine does not revert");

	/* Null arguments are survivable, because this runs in an interrupt
	 * and a fault there takes the link with it. */
	CHECK(x8h7x_exchange_done(NULL, X8H7X_EXCHANGE_BYTES, &a) == 0,
	      "a null machine returns 0");
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_BYTES, NULL) == 0,
	      "a null arm returns 0");
	CHECK(x8h7x_build_target(NULL) == 0u, "a null machine has target 0");

	return 0;
}
