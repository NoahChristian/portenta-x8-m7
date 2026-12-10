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

/*
 * Slots the engine may not be armed into: completed and unclaimed, plus the
 * one the consumer is holding. They are contiguous and end just before
 * `rx_slot`, so `rx_slot` is free exactly while this is below the depth.
 */
static uint8_t rx_in_use(const struct x8h7x *x)
{
	return (uint8_t)(x->rx_filled + x->rx_parsing);
}

/*
 * The next slot round the ring.
 *
 * A COMPARISON RATHER THAN A REMAINDER, because this runs in the completion
 * interrupt and the depth is a variable - so `%` would be a hardware divide
 * on the arming path, which is the one path in this transport that must not
 * grow. The two are identical for any index already below the depth, which
 * every index here is.
 */
static uint8_t rx_next(const struct x8h7x *x, uint8_t slot)
{
	uint8_t n = (uint8_t)(slot + 1u);

	return (n >= x->rx_depth) ? 0u : n;
}

static uint8_t tx_next(const struct x8h7x *x, uint8_t slot)
{
	uint8_t n = (uint8_t)(slot + 1u);

	return (n >= x->tx_depth) ? 0u : n;
}

/*
 * WHAT THE PERIPHERAL IS ARMED FOR, IN ITS OWN DATA FRAMES, which is also
 * what a complete exchange reports moving.
 *
 *   P  one word short of the transferred length: the check unit appends
 *      the last word out of a register, and the engine never sees it.
 *   S  every byte of the transferred length: there is no check field.
 *
 * Both are the same 2,048 clocks at the fallback length. Derived here from
 * the format and the length rather than kept as a field, so the arming and
 * the completion cannot disagree about it.
 */
static uint16_t armed_frames(const struct x8h7x *x)
{
	if (x->format == X8H7X_FORMAT_S) {
		return (uint16_t)(x->exchange_words * X8H7_WORD_BYTES);
	}
	return (uint16_t)(x->exchange_words - 1u);
}

static void arm_active(struct x8h7x *x, struct x8h7x_arm *arm)
{
	/*
	 * A STAGED FORMAT COMES INTO FORCE HERE, at the same boundary as a
	 * length and for the same reason: no transfer is in flight, so none
	 * can be judged against a format it was not armed in. Only staged at
	 * the fallback length, where both formats clock the same.
	 */
	if (x->pending_format != x->format) {
		x->format = x->pending_format;
		/* A new format has not failed yet. */
		x->idle_run = 0u;
		if (x->format == X8H7X_FORMAT_S) {
			x->stats.to_stock++;
		} else {
			x->stats.to_project++;
		}
	}

	/*
	 * A staged length comes into force HERE and nowhere else. This is the
	 * one instant at which no transfer is in flight, so it is the only
	 * instant at which changing the length cannot make a transfer already
	 * running be judged against a length it was not armed for.
	 */
	if (x->pending_words != 0u) {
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
			/*
			 * NOTHING GATES THE LENGTH HERE. It applies at this
			 * arming, two after the command. The division of the
			 * arena must not depend on the length in force: it is
			 * divided once, for the largest length the build
			 * allows - see `x8h7x_rx_depth`.
			 *
			 * See docs/notes/shared/x8h7_xchg.md, "Nothing gates the length".
			 */
			x->exchange_words = x->pending_words;
			x->pending_words = 0u;
			x->stats.sizes_taken++;
			/* A new length has not failed yet, so the run that
			 * might have been counting against the old one does
			 * not carry over. */
			x->idle_run = 0u;
			/*
			 * AND THE CONTROLLER HAS NOT FOLLOWED YET, so the
			 * exchanges between here and its own switch will fail
			 * and must not be allowed to retreat this end before
			 * they have had a chance to succeed. See
			 * X8H7X_SETTLE_LIMIT, which also explains why this is
			 * not a flow-control hold: what is being waited for is
			 * an exchange FROM the controller, and holding the
			 * line would be waiting for the thing the line
			 * prevents.
			 */
			x->settle_left = (uint16_t)X8H7X_SETTLE_LIMIT;
			x->stats.settles++;
		}
	}

	arm->offset = 0u;
	/*
	 * IN FORMAT P THE ARMED COUNT IS ONE WORD SHORT OF THE TRANSFERRED
	 * LENGTH. The peripheral's check unit appends the last word itself, out
	 * of a register, without the memory-access engine seeing it - so the
	 * engine is programmed for everything except that word. Arming the
	 * full transferred length would make the part clock one word too many
	 * and the controller would see a transfer longer than it asked for.
	 * Format S has no check word, so it arms every byte. See
	 * `armed_frames`.
	 */
	arm->len_frames = armed_frames(x);
	arm->format = x->format;
	arm->tx_buf = x->tx_slot;
	arm->rx_buf = x->rx_slot;
	/*
	 * THE LADDER, AND ALL THREE RUNGS COME FROM THE SAME NUMBER:
	 *
	 *   two or more slots free   run; the controller is not held off
	 *   exactly one free         held off, but still armed - so an
	 *                            exchange already in flight has somewhere
	 *                            to land, which is the one thing back
	 *                            pressure cannot prevent
	 *   none free                parked; nothing is armed, so no bytes
	 *                            can arrive at all
	 *
	 * The middle rung is why depth is needed for the hold-off to work and
	 * the bottom one is why no packet is ever dropped.
	 *
	 * A LENGTH CHANGE DOES NOT PARK IT. The slots are sized for the
	 * largest length this build allows, so they hold any length that can
	 * come into force and nothing about a change needs the engine idle.
	 */
	arm->park = (x8h7x_rx_free(x) == 0u) ? 1u : 0u;
}

void x8h7x_init(struct x8h7x *x, struct x8h7x_arm *arm)
{
	x8h7x_init_as(x, arm, (uint8_t)X8H7X_BOOT_FORMAT);
}

uint8_t x8h7x_format(const struct x8h7x *x)
{
	return (x == NULL) ? (uint8_t)X8H7X_FORMAT_P : x->format;
}

void x8h7x_init_as(struct x8h7x *x, struct x8h7x_arm *arm, uint8_t format)
{
	if (x == NULL) {
		return;
	}

	/* Anything but the two known formats starts in P, which is what
	 * every build before format S knew. */
	x->format = (format == X8H7X_FORMAT_S) ? (uint8_t)X8H7X_FORMAT_S
					       : (uint8_t)X8H7X_FORMAT_P;
	x->pending_format = x->format;
	x->stats.to_stock = 0u;
	x->stats.to_project = 0u;

	/*
	 * SLOT 0 IS ARMED, AND IT IS WHAT THE CALLER BUILT INTO. There is no
	 * instant at which this side is armed with nothing to send, because
	 * the controller may clock an exchange at any moment - so the slot the
	 * caller filled is the slot armed, and nothing is left waiting behind
	 * it.
	 */
	x->tx_slot = 0u;
	x->tx_send = 1u;
	x->tx_fill = 1u;
	x->tx_full = 0u;
	x->tx_depth = (uint8_t)X8H7X_RX_DEPTH_MIN;
	/* The incoming ring starts where the outgoing one does; they diverge
	 * from the first exchange that is handed up. */
	x->rx_slot = 0u;
	x->rx_take = 0u;
	x->rx_filled = 0u;
	x->rx_parsing = 0u;
	/*
	 * THE FLOOR, NOT THE WANT, until the transport says what it carved.
	 * The transport owns the memory, so it is the only thing that knows
	 * how many slots the length in force leaves room for - but this struct
	 * must never hold a depth of zero, because every index here advances
	 * against it and a zero would wrap `rx_next` to a slot that does not
	 * exist. Two is the depth every length can serve.
	 */
	x->rx_depth = (uint8_t)X8H7X_RX_DEPTH_MIN;
	x->exchange_words = (uint16_t)X8H7X_EXCHANGE_WORDS;
	x->pending_words = 0u;
	x->pending_delay = 0u;
	x->idle_run = 0u;
	/*
	 * NO SETTLING AT BOOT, deliberately. The boot length IS the fallback,
	 * so there is nothing for the controller to follow to - and forgiving
	 * the first 256 failures of a link that never works would delay the
	 * one signal that says so.
	 */
	x->settle_left = 0u;
	x->stats.exchanges = 0u;
	x->stats.short_exchanges = 0u;
	x->stats.sizes_taken = 0u;
	x->stats.sizes_refused = 0u;
	x->stats.reverts = 0u;
	/* THE LIST IS EXPLICIT, SO A NEW FIELD HAS TO BE ADDED HERE. These
	 * two were not, and the selftest's second case counted the first
	 * case's window as well as its own. */
	x->stats.settles = 0u;
	x->stats.settle_forgiven = 0u;
	x->stats.rx_high = 0u;
	x->stats.tx_empty = 0u;
	x->stats.tx_high = 0u;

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
	 * ONLY IN FORMAT P, and not while a switch out of it is staged. The
	 * check field is what makes a length change safe; format S has none,
	 * and its only other party is a driver that never commands a length.
	 */
	if (x->format != X8H7X_FORMAT_P ||
	    x->pending_format != X8H7X_FORMAT_P) {
		x->stats.sizes_refused++;
		return 0;
	}

	/*
	 * `n` IS A WORD COUNT. See X8H7X_EXCHANGE_WORDS for why the unit
	 * changed and what it is a count of - the transferred length, which is
	 * what both memory-access engines are programmed with.
	 *
	 * The lower bound is the fallback, because a length below it would
	 * leave nowhere to retreat to: the fallback itself would be an
	 * increase, and the two sides would be negotiating upward from a
	 * state they entered by failing.
	 *
	 * A WHOLE NUMBER OF MAXIMUM BURSTS: the controller takes the largest
	 * burst up to 32 that divides the length, so any other length clocks
	 * in smaller, slower bursts.
	 *
	 * See docs/notes/shared/x8h7_xchg.md, "Why lengths are whole bursts".
	 */
	if (n < (uint16_t)X8H7X_EXCHANGE_FALLBACK ||
	    (n % (uint16_t)X8H7_BURST_WORDS) != 0u) {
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
#if X8H7X_EXCHANGE_MAX_WORDS < UINT16_MAX
	if (n > (uint16_t)X8H7X_EXCHANGE_MAX_WORDS) {
		x->stats.sizes_refused++;
		return 0;
	}
#endif

	/* Already in force and nothing staged: accepted, with nothing to do.
	 * Counted as taken so a caller that commands the current size sees
	 * agreement rather than silence. */
	if (n == x->exchange_words && x->pending_words == 0u) {
		return 1;
	}

	x->pending_words = n;
	/*
	 * One arming of delay, so the reply to this command is clocked at the
	 * length the controller is still using. See `pending_delay`.
	 */
	x->pending_delay = 1u;
	return 1;
}

uint16_t x8h7x_exchange_words(const struct x8h7x *x)
{
	if (x == NULL) {
		return 0u;
	}

	return x->exchange_words;
}

void x8h7x_note_valid(struct x8h7x *x)
{
	if (x != NULL) {
		x->idle_run = 0u;
		/*
		 * AND THE SETTLING WINDOW CLOSES HERE, EARLY.
		 *
		 * A valid exchange is proof the controller is clocking the
		 * length this end is armed for, which is the whole thing the
		 * window was waiting for. Leaving it open past that would go
		 * on forgiving failures that are no longer explained by a
		 * switch in progress - so the detector would be blunted for
		 * the rest of the window every time a length was commanded.
		 */
		x->settle_left = 0u;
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
	if (x->exchange_words == (uint16_t)X8H7X_EXCHANGE_FALLBACK &&
	    x->pending_words == 0u) {
		return 0;
	}

	/*
	 * CLEARED WITH THE LENGTH, NOT WITH THE RUN. It is reset here rather
	 * than beside `idle_run` above so that the early return just taken -
	 * already at the fallback, nothing to change - leaves the maximum
	 * alone. A length that is failing at the fallback is the one case
	 * where the worst run matters most, and zeroing it on every failed
	 * revert attempt would erase it on exactly that link.
	 */
	x->stats.idle_run_max = 0u;

	x->pending_words = (uint16_t)X8H7X_EXCHANGE_FALLBACK;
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

	/*
	 * THE SETTLING WINDOW, AND IT IS CHECKED BEFORE THE RUN IS TOUCHED.
	 *
	 * A length change has just come into force and the controller has not
	 * followed yet, so this failure is the expected cost of the switch
	 * rather than evidence against the length. Forgiving it means not
	 * advancing the run at all - advancing it and then declining to act
	 * would leave the counter primed, so the first failure after the
	 * window closed would retreat immediately.
	 *
	 * The superframe behind this failure has already been discarded by the
	 * caller. Nothing invalid is delivered because of this.
	 */
	if (x->settle_left != 0u) {
		x->settle_left--;
		x->stats.settle_forgiven++;
		return 0;
	}

	x->idle_run++;
	/*
	 * TRACKED HERE RATHER THAN AT THE REVERT, because the runs that never
	 * reach the limit are the ones worth knowing about: a revert records
	 * itself, and a run of seven does not.
	 */
	if ((uint32_t)x->idle_run > x->stats.idle_run_max) {
		x->stats.idle_run_max = (uint32_t)x->idle_run;
	}
	if (x->idle_run < (uint16_t)X8H7X_IDLE_LIMIT) {
		return 0;
	}

	/* The run is reset inside the fallback, so a refused one does not
	 * leave the counter at the limit and revert on the next exchange. */
	if (x8h7x_fallback(x)) {
		return 1;
	}

	/*
	 * ALREADY AT THE FALLBACK LENGTH, so the length is not the problem and
	 * the format is the next suspect: stage the other one. Not counted as a
	 * revert, which records length failures. The run was cleared by the
	 * fallback call; it is cleared again where the switch takes effect.
	 */
	if (x->pending_format == x->format) {
		x->pending_format = (x->format == X8H7X_FORMAT_S)
				    ? (uint8_t)X8H7X_FORMAT_P
				    : (uint8_t)X8H7X_FORMAT_S;
	}
	return 0;
}

int x8h7x_note_stopped(struct x8h7x *x)
{
	if (x == NULL) {
		return 0;
	}

	/*
	 * Forgiven while settling, and it spends one of the window - so a
	 * length the other end never follows to is still abandoned, after the
	 * window rather than on the first stop. See X8H7X_SETTLE_LIMIT.
	 */
	if (x->settle_left != 0u) {
		x->settle_left--;
		x->stats.settle_forgiven++;
		return 0;
	}

	/*
	 * NO IDLE RUN HERE, unlike an invalid exchange. A stop is not weak
	 * evidence that something is wrong with the length; it is the
	 * peripheral reporting that the two counts differ. Requiring eight of
	 * them would leave a link stopped for eight exchanges that cannot
	 * complete.
	 */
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
	/*
	 * COMPARED AGAINST WHAT WAS ARMED, which is one word less than the
	 * transferred length - the same derivation as in `arm_active`, and for
	 * the same reason: the word the check unit appends never passes the
	 * engine, so the engine's own count can never reach the transferred
	 * length. Comparing against that would count every correct exchange
	 * as short, and the idle run that followed would drive a working link
	 * to the fallback.
	 */
	/* In the frames of the format this transfer was armed in, which is the
	 * format in force: a staged switch has not been armed yet. */
	if (moved != armed_frames(x)) {
		/*
		 * Short. The controller released slave-select before the
		 * agreed length, so whatever arrived is a fragment and the
		 * outgoing superframe did not all go out. Nothing is handed
		 * up; the same buffer is re-armed so the next falling edge
		 * finds the peripheral ready.
		 */
		x->stats.short_exchanges++;
		arm_active(x, arm);
		return X8H7X_SHORT;
	}

	x->stats.exchanges++;

	/*
	 * ==================================================================
	 * THE OUTGOING SLOT HAS BEEN CLOCKED, so it is free.
	 * ==================================================================
	 *
	 * The transport zeroes its header when it sees this return, which is
	 * what turns a freed slot into an empty superframe rather than a
	 * repeat of the one just sent. This layer cannot do it: it writes no
	 * bytes.
	 */
	if (x->tx_full != 0u) {
		/* Something is built and waiting: arm the oldest of them, so
		 * superframes leave in the order they were built. */
		x->tx_slot = x->tx_send;
		x->tx_send = tx_next(x, x->tx_send);
		x->tx_full--;
	} else {
		/*
		 * NOTHING BUILT, SO THE NEXT EXCHANGE GOES OUT EMPTY. The
		 * same slot is armed again, carrying the zeroed header the
		 * transport wrote - a superframe declaring no payload, which
		 * the protocol allows and the far end parses as nothing.
		 *
		 * THIS IS WHERE THE DUPLICATE USED TO HAPPEN. The same slot
		 * was re-armed with its CONTENTS intact, so every subframe in
		 * it was delivered a second time, and the count was described
		 * as harmless.
		 */
		x->stats.tx_empty++;
	}

	/*
	 * ==================================================================
	 * THE RING ADVANCES HERE, OUTSIDE THAT DECISION, and putting it
	 * inside was the defect.
	 * ==================================================================
	 *
	 * This return hands the finished exchange to the consumer, so from
	 * this instant the consumer owns the slot that was just filled and the
	 * next transfer must fill another. While the advance lived in the
	 * `ready` branch above, an exchange with nothing new to send left both
	 * indices alone and the receive engine was re-armed into the slot the
	 * consumer had just been handed - the hardware writing one end of a
	 * buffer while the parser read the other.
	 *
	 * It could not be seen in a passing run, and the check field would not
	 * catch it either, because the field is computed over the bytes the
	 * engine delivered and the corruption arrives after that.
	 */

	/*
	 * ==================================================================
	 * UNREACHABLE BY CONSTRUCTION, and kept as the trap that says so.
	 * ==================================================================
	 *
	 * The engine is never armed with no slot free (`arm->park` leaves it
	 * idle instead), so reaching here would mean the peripheral completed
	 * a transfer this side never armed. NOTHING IS PUBLISHED AND NO INDEX
	 * MOVES, so a slot the consumer owns is never overwritten. The
	 * transport's count of this return is to read zero forever.
	 *
	 * See docs/notes/shared/x8h7_xchg.md, "The unreachable no-slot return".
	 */
	if (rx_in_use(x) >= x->rx_depth) {
		arm_active(x, arm);
		return X8H7X_NO_SLOT;
	}

	x->rx_filled++;
	if (rx_in_use(x) > x->stats.rx_high) {
		x->stats.rx_high = rx_in_use(x);
	}
	x->rx_slot = rx_next(x, x->rx_slot);

	arm_active(x, arm);
	return X8H7X_TAKEN;
}

int x8h7x_rx_depth(struct x8h7x *x, uint8_t depth)
{
	if (x == NULL) {
		return 0;
	}
	if (depth < X8H7X_RX_DEPTH_MIN || depth > X8H7X_RX_DEPTH_MAX) {
		return 0;
	}
	/* Nothing may be outstanding: this resets the indices, and the slot
	 * addresses behind them are about to change. */
	if (rx_in_use(x) != 0u) {
		return 0;
	}

	x->rx_depth = depth;
	x->rx_slot = 0u;
	x->rx_take = 0u;
	x->rx_filled = 0u;
	x->rx_parsing = 0u;
	return 1;
}

uint8_t x8h7x_rx_free(const struct x8h7x *x)
{
	if (x == NULL) {
		return 0u;
	}
	if (rx_in_use(x) >= x->rx_depth) {
		return 0u;
	}
	return (uint8_t)(x->rx_depth - rx_in_use(x));
}

int x8h7x_rx_hold(const struct x8h7x *x)
{
	/*
	 * TWO, NOT ONE. One free slot is the slot the engine is armed into,
	 * which an exchange already in flight is entitled to fill. The
	 * hold-off has to be in force before that, or it arrives after the
	 * transfer it was meant to stop has begun.
	 */
	return (x8h7x_rx_free(x) < 2u) ? 1 : 0;
}

int x8h7x_rx_pending(const struct x8h7x *x)
{
	if (x == NULL) {
		return 0;
	}
	return (x->rx_filled != 0u) ? 1 : 0;
}

int x8h7x_rx_take(struct x8h7x *x, uint8_t *slot)
{
	if (x == NULL || slot == NULL) {
		return 0;
	}
	if (x->rx_filled == 0u) {
		return 0;
	}
	/*
	 * ONE AT A TIME. The consumer parses in place, so a second take
	 * before the first is released would hand out a slot while still
	 * counting only one as held - and the arithmetic that keeps the engine
	 * off the slot being parsed would be wrong by one.
	 */
	if (x->rx_parsing != 0u) {
		return 0;
	}

	*slot = x->rx_take;
	x->rx_take = rx_next(x, x->rx_take);
	x->rx_filled--;
	x->rx_parsing = 1u;
	return 1;
}

void x8h7x_rx_release(struct x8h7x *x)
{
	if (x == NULL) {
		return;
	}
	x->rx_parsing = 0u;
}

int x8h7x_tx_depth(struct x8h7x *x, uint8_t depth)
{
	if (x == NULL) {
		return 0;
	}
	if (depth < X8H7X_RX_DEPTH_MIN || depth > X8H7X_RX_DEPTH_MAX) {
		return 0;
	}
	/* Nothing built and waiting: the slot addresses are about to move,
	 * and a built superframe would be left at an address nothing arms. */
	if (x->tx_full != 0u) {
		return 0;
	}

	x->tx_depth = depth;
	/*
	 * THE ARMED SLOT BECOMES SLOT 0, AND ITS CONTENTS ARE FORFEIT.
	 *
	 * Slot 0 is the base of the arena at every division, so it is the one
	 * slot whose address a carve does not move - but the superframe that
	 * was armed may have been in slot N, whose bytes are now somewhere
	 * else entirely. There is nothing to copy them to safely while the
	 * engine may be reading, so the transport zeroes slot 0's header
	 * after a carve and the next exchange goes out EMPTY. One empty
	 * exchange at a length change is nothing beside what a length change
	 * already costs, and the alternative is clocking a stale header over
	 * a slot the producer never wrote.
	 */
	x->tx_slot = 0u;
	x->tx_send = 1u;
	x->tx_fill = 1u;
	return 1;
}

uint8_t x8h7x_tx_free(const struct x8h7x *x)
{
	uint8_t used;

	if (x == NULL) {
		return 0u;
	}
	/* The armed slot is never available, hence the plus one. */
	used = (uint8_t)(x->tx_full + 1u);
	if (used >= x->tx_depth) {
		return 0u;
	}
	return (uint8_t)(x->tx_depth - used);
}

int x8h7x_tx_claim(struct x8h7x *x, uint8_t *slot)
{
	if (x == NULL || slot == NULL) {
		return 0;
	}
	/*
	 * NOTHING HERE GATES ON A STAGED LENGTH. A version of this refused a
	 * claim while a rise was staged, to drain the outgoing ring so the
	 * arena could be re-divided - and the drain took long enough that the
	 * idle run replaced the staged rise with the fallback before it ever
	 * applied. The arena is not re-divided any more, so there is nothing
	 * to drain for.
	 */
	if (x8h7x_tx_free(x) == 0u) {
		return 0;
	}

	/*
	 * `tx_fill` IS ONLY SAFE TO HAND OUT BECAUSE OF THE CHECK ABOVE. With
	 * no free slot it can be the armed one - the indices meet there - so
	 * returning it unconditionally would have the producer build into the
	 * buffer the engine is clocking.
	 *
	 * NOT ADVANCED HERE, so a claim that is not followed by a build can be
	 * repeated without losing a slot. The advance is in `x8h7x_tx_built`,
	 * where the slot's contents actually exist.
	 */
	*slot = x->tx_fill;
	return 1;
}

void x8h7x_tx_built(struct x8h7x *x)
{
	if (x == NULL) {
		return;
	}
	/*
	 * REFUSED IF NOTHING WAS CLAIMABLE. The contract is claim then build
	 * then declare, and a declare without a claim would count a slot that
	 * holds nothing - which puts `tx_full` above what the ring has and
	 * sends the engine to a slot the producer never wrote. The producer
	 * checks the claim; this is what makes a producer that does not fail
	 * safely rather than silently.
	 */
	if (x8h7x_tx_free(x) == 0u) {
		return;
	}

	x->tx_fill = tx_next(x, x->tx_fill);
	x->tx_full++;
	if (x->tx_full > x->stats.tx_high) {
		x->stats.tx_high = x->tx_full;
	}
}

/* ------------------------------------------------------------- selftest */

#define CHECK(cond, name)                                                     \
	do {                                                                  \
		if (!(cond)) {                                                \
			x8h7x_selftest_failed_case = (name);                  \
			return -1;                                            \
		}                                                             \
	} while (0)

/*
 * A completion followed by a consumer that keeps up.
 *
 * WHY THE CASES BELOW GO THROUGH THIS RATHER THAN CALLING THE COMPLETION
 * DIRECTLY. Most of them are about the outgoing side or the length in force,
 * and the receive ring is incidental to them - but it is not inert: at the
 * minimum depth two undrained completions fill it and the third is correctly
 * refused. Without a consumer, every such case would fail at its third
 * exchange for a reason that has nothing to do with what it is testing, and
 * the obvious repair - raising the depth - would mean none of them ever ran
 * at the depth the transport uses at the largest exchange it can serve.
 *
 * The ring's own cases below call the completion directly, because for them
 * the consumer falling behind is the subject.
 */
/*
 * Complete an exchange of `transferred` words and drain the slot it filled.
 *
 * TAKES THE TRANSFERRED LENGTH AND SUBTRACTS THE CHECK WORD HERE, so every
 * case below reads in the unit the link is negotiated in. The peripheral
 * reports what its memory-access engine moved, which is one word short of
 * the transferred length because the check unit appends the last word out of
 * a register. Doing that subtraction at each call site would put the same
 * off-by-one in twenty places and make the cases harder to read than the
 * code they test.
 */
static int done_drained(struct x8h7x *x, uint16_t transferred,
			struct x8h7x_arm *arm)
{
	uint16_t moved = (uint16_t)(transferred - 1u);
	int rc = x8h7x_exchange_done(x, moved, arm);
	uint8_t slot;

	if (rc == X8H7X_TAKEN && x8h7x_rx_take(x, &slot)) {
		x8h7x_rx_release(x);
	}
	return rc;
}

/* The same for format S, where a complete exchange moves every byte of the
 * fallback length and there is no check word to leave out. */
static int done_stock(struct x8h7x *x, struct x8h7x_arm *arm)
{
	int rc = x8h7x_exchange_done(x, (uint16_t)X8H7_FALLBACK_BYTES, arm);
	uint8_t slot;

	if (rc == X8H7X_TAKEN && x8h7x_rx_take(x, &slot)) {
		x8h7x_rx_release(x);
	}
	return rc;
}

int x8h7x_selftest(void)
{
	struct x8h7x x;
	struct x8h7x_arm a;
	uint8_t slot;
	int rc;

	x8h7x_selftest_failed_case = NULL;

	/* Starts on set 0, armed for a whole exchange from the beginning. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(a.tx_buf == 0u, "init arms set 0");
	CHECK(a.offset == 0u, "init arms offset 0");
	/*
	 * ONE WORD SHORT OF THE TRANSFERRED LENGTH, and this case used to
	 * assert the whole of it.
	 *
	 * The peripheral's check unit appends the last word out of a register,
	 * so the memory-access engine never sees it and must not be programmed
	 * for it. Asserting the full length here would pass only on a build
	 * where the engine clocks one word too many, which the controller sees
	 * as a transfer longer than it asked for.
	 */
	CHECK(a.len_frames == X8H7X_EXCHANGE_WORDS - 1u,
	      "init arms every word except the one the check unit appends");
	CHECK(x8h7x_tx_claim(&x, &slot) == 1, "a slot is free to build into");
	CHECK(slot == 1u, "and it is not the one being clocked");

	/*
	 * A full exchange with nothing new built: completes, goes out EMPTY
	 * next time, and says so.
	 *
	 * THIS IS THE DUPLICATE CASE. The same slot is armed again - there is
	 * nothing else to arm - and what makes that safe is the transport
	 * zeroing its header, so an empty superframe goes out rather than the
	 * previous one a second time.
	 */
	rc = done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(rc == 1, "a full exchange completes");
	CHECK(x.stats.exchanges == 1u, "a completed exchange is counted");
	CHECK(x.stats.tx_empty == 1u,
	      "nothing built means the next exchange carries nothing");
	CHECK(a.tx_buf == 0u, "and the same slot is armed to carry it");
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

	/* Claim a slot, declare it built, and the next exchange carries it. */
	CHECK(x8h7x_tx_claim(&x, &slot) == 1, "a slot is free");
	CHECK(slot == 1u, "the one after the armed one");
	x8h7x_tx_built(&x);
	CHECK(x.tx_full == 1u, "which is now built and waiting");
	CHECK(x8h7x_tx_free(&x) == 0u,
	      "and at the minimum depth that leaves nothing free, because the "
	      "armed slot is never available");
	rc = done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(rc == 1, "a full exchange completes after a build");
	CHECK(a.tx_buf == 1u, "the built slot is what gets armed");
	CHECK(x.stats.tx_empty == 1u, "and nothing went out empty for it");
	CHECK(x.tx_full == 0u, "with nothing left waiting behind it");

	/* And back again, so the alternation is not a one-off. */
	CHECK(x8h7x_tx_claim(&x, &slot) == 1, "the clocked slot is free again");
	CHECK(slot == 0u, "which at this depth is the one just freed");
	x8h7x_tx_built(&x);
	rc = done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(rc == 1, "the second swap completes");
	CHECK(a.tx_buf == 0u, "the slots alternate");

	/* A PASS THAT FINDS NOTHING TO SEND MUST LEAVE THE RING ALONE.
	 *
	 * This end having nothing to say is ordinary rather than exceptional:
	 * the exchange is full duplex and the far end may be streaming into a
	 * side with no reply to make. What goes out then is an empty frame,
	 * which the completion handler already leaves in the armed slot, so
	 * the producer has nothing to declare.
	 *
	 * Declaring one anyway is what stopped the board at a 32 MHz core
	 * clock: at the minimum depth the ring has a single spare slot, one
	 * payload-free frame counted as occupancy filled it, and the firmware
	 * asks whether a slot holds payload before requesting a clock - so
	 * nothing was requested, nothing was clocked, no completion freed the
	 * slot, and the consumer never ran again. The ring must be unchanged
	 * by a claim that is not declared. */
	CHECK(x.tx_full == 0u, "nothing is waiting to go");
	CHECK(x8h7x_tx_free(&x) == 1u, "and one slot is free to build into");
	CHECK(x8h7x_tx_claim(&x, &slot) == 1, "which the producer may claim");
	CHECK(x8h7x_tx_free(&x) == 1u,
	      "a claim that is never declared leaves the ring as it was");
	CHECK(x8h7x_tx_claim(&x, &slot) == 1,
	      "so the pass after it can claim the same slot again");
	CHECK(x.tx_full == 0u, "with nothing counted as waiting behind it");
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
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	rc = done_drained(&x, 3u, &a);
	CHECK(rc == 0, "a short exchange is not handed up");
	CHECK(x.stats.short_exchanges == 1u, "a short exchange is counted");
	CHECK(x.stats.exchanges == 0u, "a short exchange is not a completion");
	CHECK(a.tx_buf == 0u, "a short exchange re-arms the same set");
	CHECK(a.len_frames == X8H7X_EXCHANGE_WORDS - 1u,
	      "and armed for every word except the check unit's");
	/* AND THE RECEIVE SET MUST NOT MOVE HERE. Nothing was handed up, so
	 * no thread owns a buffer, and flipping would strand the partial
	 * bytes in a set nothing is going to read or overwrite next. */
	CHECK(a.rx_buf == 0u,
	      "a short exchange leaves the receive set alone, because nothing "
	      "was handed up");

	/* Zero bytes is short, not a completion - the case where the
	 * controller asserted and released without clocking. */
	rc = done_drained(&x, 0u, &a);
	CHECK(rc == 0, "zero bytes is short");
	CHECK(x.stats.short_exchanges == 2u, "zero bytes is counted short");

	/* One byte MORE than agreed cannot happen with a fixed transfer size,
	 * and is treated as short rather than silently accepted, because the
	 * alternative is trusting a length the peripheral contradicts. */
	rc = done_drained(&x, (uint16_t)(X8H7X_EXCHANGE_WORDS + 1u), &a);
	CHECK(rc == 0, "over-length is not a completion");
	CHECK(x.stats.short_exchanges == 3u, "over-length is counted");

	/* A short exchange must not lose a superframe that was already built,
	 * and must not count it as having gone out. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_tx_claim(&x, &slot) == 1, "claim a slot");
	x8h7x_tx_built(&x);
	rc = done_drained(&x, 10u, &a);
	CHECK(rc == 0, "short with a built superframe is still short");
	CHECK(x.tx_full == 1u, "a short exchange keeps it waiting");
	CHECK(x.stats.tx_empty == 0u, "and nothing is counted as empty");
	CHECK(a.tx_buf == 0u,
	      "with the same slot re-armed, because nothing was clocked out of "
	      "it either");
	rc = done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(a.tx_buf == 1u, "and the next full exchange arms the built one");

	/* ------------------------------------------- a negotiated length */

	/* The default is in force from the start, so a build that never
	 * negotiates behaves exactly as it did before this was added. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_WORDS,
	      "the default length is in force after init");

	/* A commanded length is STAGED, not applied. This is the property the
	 * two fields exist for: a transfer armed at the old length is still
	 * in flight when the command arrives, and it has to be judged against
	 * the length it was armed at. */
	CHECK(x8h7x_set_exchange(&x, 2048u) == 1, "a valid length is accepted");
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_WORDS,
	      "a commanded length does not take effect immediately");
	CHECK(x.stats.sizes_taken == 0u, "nor is it counted before it is armed");

	/* The in-flight transfer still completes against the OLD length. Had
	 * the command applied at once this would be counted short, and eight
	 * of those would revert a link that is working. */
	rc = done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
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
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_WORDS,
	      "one arming of delay keeps the old length for the reply");
	CHECK(a.len_frames == X8H7X_EXCHANGE_WORDS - 1u,
	      "so the reply is armed at the old length");
	CHECK(x.stats.sizes_taken == 0u, "and nothing is counted taken yet");

	/*
	 * The arming after THAT applies it, the reply having been clocked.
	 *
	 * TWO ARMINGS AND NOTHING ELSE WAITED ON, which is what it was before
	 * the rings existed and what it is again. Holding a rise back until
	 * the rings were idle made it miss the far end's deadline - see the
	 * note in `arm_active`.
	 */
	rc = done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(rc == 1, "the reply exchange completes at the old length");
	CHECK(x8h7x_exchange_words(&x) == 2048u, "the new length is now in force");
	CHECK(a.len_frames == 2048u - 1u, "and the arming uses it");
	CHECK(a.park == 0u, "with nothing parked on account of it");
	CHECK(x.stats.sizes_taken == 1u, "taking a length is counted once");

	/* Now the old length is what counts short, which is the other half of
	 * the comparison following the length in force. */
	rc = done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(rc == 0, "the old length is short once the new one is in force");
	rc = done_drained(&x, 2048u, &a);
	CHECK(rc == 1, "and the new length completes");

	/* REFUSED, NOT CLAMPED - and each refusal leaves the length in force
	 * untouched, so a bad command cannot take the link down. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	/*
	 * THE NUMBERS HERE ARE WORDS NOW, so the cases that used to be about
	 * bytes say something different and had to be rewritten rather than
	 * rescaled. 128 was below the fallback in bytes; in words it is 512
	 * bytes, a legal length and a multiple of 32, so it is accepted - and
	 * a case asserting it refused would now be asserting a defect.
	 */
	CHECK(x8h7x_set_exchange(&x, 32u) == 0,
	      "below the fallback is refused, even on a burst boundary");
	CHECK(x8h7x_set_exchange(&x, 65535u) == 0,
	      "a count that is not a whole number of bursts is refused");
	CHECK(x8h7x_set_exchange(&x, 1022u) == 0,
	      "1022 words is refused: 31.9 bursts, so a short tail at the end");
	CHECK(x8h7x_set_exchange(&x, 68u) == 0,
	      "68 words is refused: above the fallback but not a burst "
	      "boundary, which the old multiple-of-four rule allowed");
	CHECK(x.stats.sizes_refused == 4u, "each refusal is counted");
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_WORDS,
	      "a refused command leaves the length in force alone");
	CHECK(x.pending_words == 0u, "and stages nothing");

	/* The two ends of the permitted range are accepted, so the bounds are
	 * tested from inside as well as outside. */
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_FALLBACK) == 1,
	      "the fallback itself is a valid length");
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_MAX_WORDS) == 1,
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
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command a larger length");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x8h7x_exchange_words(&x) == 4096u,
	      "which comes into force two armings later");

	/*
	 * ONE VALID EXCHANGE FIRST, WHICH CLOSES THE SETTLING WINDOW. Without
	 * it the failures below are forgiven as the cost of the switch and the
	 * limit is never reached - which is the new behavior and is checked on
	 * its own further down. This case is about the limit reverting a link
	 * that WAS working, so it starts from a length established and seen to
	 * carry an exchange.
	 */
	x8h7x_note_valid(&x);
	CHECK(x.settle_left == 0u, "a valid exchange ends the settling window");

	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT - 1u; i++) {
		CHECK(x8h7x_note_invalid(&x) == 0, "below the limit does not revert");
	}
	CHECK(x8h7x_exchange_words(&x) == 4096u, "and the length is unchanged");

	/* One more reaches the limit: the fallback is staged and counted. */
	CHECK(x8h7x_note_invalid(&x) == 1, "the limit reverts, and says so once");
	CHECK(x.stats.reverts == 1u, "a revert is counted");
	CHECK(x.pending_words == X8H7X_EXCHANGE_FALLBACK, "the fallback is staged");
	/*
	 * ONE arming, not two: a fallback is not delayed the way a commanded
	 * length is. There is no reply to protect, and a second exchange at a
	 * length already shown not to work buys nothing.
	 */
	(void)done_drained(&x, 4096u, &a);
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_FALLBACK,
	      "a fallback is in force after ONE arming");
	CHECK(a.len_frames == X8H7X_EXCHANGE_FALLBACK - 1u,
	      "which is what gets armed");

	/*
	 * ==================================================================
	 * THE SETTLING WINDOW, all three ways it has to behave.
	 * ==================================================================
	 *
	 * It exists because a length change is two writes to two processors
	 * and the link is mismatched between them. Before it, each end reached
	 * the idle limit during that window and retreated - correctly, and
	 * because the other had not moved yet - so no length above the
	 * fallback could be established at all. See X8H7X_SETTLE_LIMIT.
	 */

	/* ONE: a newly applied length survives a whole idle limit of failures,
	 * because those are the switch and not the length. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command a larger length");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x8h7x_exchange_words(&x) == 4096u, "it is in force");
	CHECK(x.settle_left == X8H7X_SETTLE_LIMIT,
	      "and the settling window is open");
	CHECK(x.stats.settles == 1u, "the window is counted");
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT + 4u; i++) {
		CHECK(x8h7x_note_invalid(&x) == 0,
		      "a failure inside the window does not revert");
	}
	CHECK(x8h7x_exchange_words(&x) == 4096u,
	      "so the commanded length is still in force past the idle limit");
	CHECK(x.idle_run == 0u,
	      "and the run was not advanced, so it is not left primed");
	CHECK(x.stats.settle_forgiven == (uint32_t)X8H7X_IDLE_LIMIT + 4u,
	      "every forgiven failure is counted");

	/* TWO: the window closes on the first valid exchange, and the detector
	 * is at full strength immediately afterwards rather than blunted for
	 * the rest of the window. */
	x8h7x_note_valid(&x);
	CHECK(x.settle_left == 0u, "a valid exchange closes it");
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT - 1u; i++) {
		CHECK(x8h7x_note_invalid(&x) == 0, "below the limit");
	}
	CHECK(x8h7x_note_invalid(&x) == 1,
	      "and the very next failure reverts, with no forgiveness left");

	/* THREE: the window EXPIRES. A length the controller never follows to
	 * must still end at the fallback, or a mistyped length would wedge the
	 * link until someone reset the part. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command it again");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x8h7x_exchange_words(&x) == 4096u, "in force");
	{
		unsigned reverted = 0u;
		unsigned i;

		/* Nothing valid ever arrives. The window is spent first, then
		 * the ordinary run, so the total is the two added together. */
		for (i = 0u; i < (unsigned)X8H7X_SETTLE_LIMIT
		     + (unsigned)X8H7X_IDLE_LIMIT; i++) {
			if (x8h7x_note_invalid(&x) == 1) {
				reverted = i + 1u;
				break;
			}
		}
		CHECK(reverted == (unsigned)X8H7X_SETTLE_LIMIT
		      + (unsigned)X8H7X_IDLE_LIMIT,
		      "a length nothing ever answers at reverts once the "
		      "window is spent, and not before");
	}
	CHECK(x.pending_words == X8H7X_EXCHANGE_FALLBACK,
	      "and the fallback is what it retreats to");

	/*
	 * FOUR: A STOPPED EXCHANGE, which is the path that actually reverted
	 * every commanded length on hardware. It went straight to the
	 * fallback, so it beat the window that every other failure respected.
	 */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command a larger length");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x8h7x_exchange_words(&x) == 4096u, "in force");
	for (unsigned i = 0u; i < 20u; i++) {
		CHECK(x8h7x_note_stopped(&x) == 0,
		      "a stop inside the window does not retreat");
	}
	CHECK(x8h7x_exchange_words(&x) == 4096u,
	      "so a switch in progress survives a stopped exchange");

	/* And once the window is closed, ONE stop is enough - a stop is the
	 * peripheral reporting the two counts differ, not weak evidence, so
	 * it does not wait for a run of eight. */
	x8h7x_note_valid(&x);
	CHECK(x8h7x_note_stopped(&x) == 1,
	      "a stop outside the window retreats on the first one");
	CHECK(x.pending_words == X8H7X_EXCHANGE_FALLBACK,
	      "straight to the fallback");

	/* A stop also SPENDS the window, so a length nothing follows to is
	 * abandoned rather than stopping forever. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command it once more");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	{
		unsigned stops = 0u;

		while (x8h7x_note_stopped(&x) == 0
		       && stops < (unsigned)X8H7X_SETTLE_LIMIT + 8u) {
			stops++;
		}
		CHECK(stops == (unsigned)X8H7X_SETTLE_LIMIT,
		      "the window is spent one stop at a time, then it "
		      "retreats");
	}

	/* A fallback overrides a command staged just before it, rather than
	 * being applied after it. Otherwise a revert would be followed
	 * immediately by a return to the length that was failing. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "stage a command");
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT; i++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(x.pending_words == X8H7X_EXCHANGE_FALLBACK,
	      "the fallback replaces the staged command");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_FALLBACK,
	      "and it is the fallback that comes into force");

	/* x8h7x_rearm applies a staged length with no exchange having
	 * completed, which is what the stall path needs: in a stall no
	 * completion is coming, so nothing would otherwise ever apply the
	 * fallback.
	 *
	 * A LENGTH IS COMMANDED FIRST, AND IT HAS TO BE. This case used to
	 * start from a fresh machine and expect the idle limit to stage the
	 * fallback, which worked only while the boot length was something
	 * other than the fallback. It is the fallback now - boot and recovery
	 * are one state, so that every path that loses synchronization lands
	 * in the same place - and a revert from the fallback to the fallback is
	 * correctly a no-op: being at the fallback and still seeing nothing
	 * says the length is not the problem. So the machine is first put
	 * somewhere there is something to retreat from, which is what a stall
	 * worth recovering from looks like anyway.
	 */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command a larger length");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x8h7x_exchange_words(&x) == 4096u, "which comes into force");
	/* The length was established and carried traffic, which is what
	 * closes the settling window. A stall worth recovering from is a link
	 * that WAS working; without this the failures below are forgiven as
	 * the cost of the switch and nothing retreats. */
	x8h7x_note_valid(&x);
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT; i++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(x.pending_words == X8H7X_EXCHANGE_FALLBACK, "fallback staged");
	x8h7x_rearm(&x, &a);
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_FALLBACK,
	      "rearm applies it without a completion");
	CHECK(a.len_frames == X8H7X_EXCHANGE_FALLBACK - 1u, "and arms it");
	CHECK(a.offset == 0u, "from the start of the buffer");
	x8h7x_rearm(NULL, &a);
	x8h7x_rearm(&x, NULL);

	/* A valid exchange resets the run, so an occasional bad one never
	 * accumulates into a revert across a long clean period. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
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
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_FALLBACK) == 1,
	      "sit at the fallback");
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x8h7x_exchange_words(&x) == X8H7X_EXCHANGE_FALLBACK, "in force");
	for (unsigned i = 0u; i < (unsigned)X8H7X_IDLE_LIMIT * 3u; i++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(x.stats.reverts == 0u,
	      "a dead link at the fallback counts no reverts");

	/* Commanding the length already in force is agreement, not a change:
	 * accepted, nothing staged, and no revert hiding behind it. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, X8H7X_EXCHANGE_WORDS) == 1,
	      "the current length is accepted");
	CHECK(x.pending_words == 0u, "and stages nothing");

	/*
	 * ==================================================================
	 * A RISE WAITS FOR THE OUTGOING RING TOO, and this case exists
	 * because the selftest passed while hardware did not.
	 * ==================================================================
	 *
	 * Every other case here drains the incoming ring and never builds
	 * into the outgoing one, so `tx_full` was always zero and a rise
	 * always applied. On the board a reply is built on nearly every pass,
	 * so `tx_full` was one - the rise applied, the transport declined to
	 * re-divide the arena because IT requires both rings idle, and the
	 * engines were armed for more bytes than a slot holds.
	 */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_rx_depth(&x, 4u) == 1, "at a depth of four");
	CHECK(x8h7x_tx_depth(&x, 4u) == 1, "on both sides");
	/* A PRODUCER THAT BUILDS ON EVERY PASS, which is what the firmware
	 * does and what no other case here models. Fill the outgoing ring. */
	while (x8h7x_tx_claim(&x, &slot)) {
		x8h7x_tx_built(&x);
	}
	CHECK(x.tx_full == 3u, "the outgoing ring fills to depth less one");
	CHECK(x8h7x_set_exchange(&x, 4096u) == 1, "command a longer length");
	CHECK(x8h7x_tx_claim(&x, &slot) == 0,
	      "the ring is full, so the producer is refused - by the RING, "
	      "not by the staged length");
	/* TWO ARMINGS AND THE RISE IS IN FORCE, with three superframes still
	 * built and waiting behind the armed one. This is the case that made
	 * the gated version fail: a busy producer means the outgoing ring is
	 * never idle, so anything that waited for it waited forever. */
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_WORDS, &a);
	CHECK(x.tx_full != 0u, "superframes are still waiting to be clocked");
	CHECK(x8h7x_exchange_words(&x) == 4096u,
	      "and the rise is in force anyway, because the slot addresses do "
	      "not depend on the length");
	CHECK(a.len_frames == 4096u - 1u, "so that is what gets armed");
	CHECK(a.park == 0u, "and nothing is parked for it");
	CHECK(x.pending_words == 0u, "with nothing left staged");

	/* ------------------------------------------------ the receive ring */

	/*
	 * THE MINIMUM IS WHAT INIT TAKES, and it is not a placeholder: it is
	 * also what the largest negotiable exchange leaves room for, so these
	 * first cases describe the transport at its ceiling.
	 */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x.rx_depth == (uint8_t)X8H7X_RX_DEPTH_MIN,
	      "init takes the minimum depth, never zero");
	CHECK(x8h7x_rx_free(&x) == (uint8_t)X8H7X_RX_DEPTH_MIN,
	      "and every slot of it is free");
	CHECK(x8h7x_rx_pending(&x) == 0, "with nothing waiting to be parsed");
	CHECK(x8h7x_rx_hold(&x) == 0, "so nothing is held off");
	CHECK(x8h7x_rx_take(&x, &slot) == 0, "and there is nothing to take");

	/* REFUSED, NOT CLAMPED. A depth the ring does not believe in would
	 * leave the transport indexing slots that are not there. */
	CHECK(x8h7x_rx_depth(&x, 1u) == 0,
	      "depth one is refused: the engine would be armed into the slot "
	      "being parsed");
	CHECK(x8h7x_rx_depth(&x, (uint8_t)(X8H7X_RX_DEPTH_MAX + 1u)) == 0,
	      "a depth past the slot array is refused");
	CHECK(x.rx_depth == (uint8_t)X8H7X_RX_DEPTH_MIN,
	      "and a refused depth leaves the one in force alone");
	CHECK(x8h7x_rx_depth(&x, 4u) == 1, "a depth in range is taken");
	CHECK(x8h7x_rx_free(&x) == 4u, "and all four slots are free");

	/*
	 * ==================================================================
	 * THE HOLD-OFF LEADS BY ONE EXCHANGE. This is the case the depth
	 * exists for, and the one no amount of processor speed can pass.
	 * ==================================================================
	 *
	 * Filling with no consumer, the line has to come on while a slot is
	 * still free - because back pressure cannot retract an exchange the
	 * controller has already begun, and that exchange is entitled to land
	 * somewhere.
	 */
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, &a) == X8H7X_TAKEN,
	      "the first completion is taken");
	CHECK(a.rx_buf == 1u, "and the engine moves on to the next slot");
	CHECK(x8h7x_rx_free(&x) == 3u, "three left");
	CHECK(x8h7x_rx_hold(&x) == 0, "no hold-off with three free");
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, &a) == X8H7X_TAKEN,
	      "the second completion is taken");
	CHECK(x8h7x_rx_hold(&x) == 0, "nor with two");
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, &a) == X8H7X_TAKEN,
	      "the third completion is taken");
	CHECK(x8h7x_rx_free(&x) == 1u, "one slot left");
	CHECK(x8h7x_rx_hold(&x) == 1,
	      "and THAT is where the hold-off comes on: one free slot, for the "
	      "exchange that may already be in flight");
	CHECK(a.park == 0u,
	      "and it is still armed for, because a hold-off cannot retract a "
	      "transfer the controller has already begun");
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, &a) == X8H7X_TAKEN,
	      "the exchange already in flight still has somewhere to land");
	CHECK(x8h7x_rx_free(&x) == 0u, "which fills the ring");
	CHECK(x.stats.rx_high == 4u, "the high-water mark reaches the depth");

	/*
	 * ==================================================================
	 * AND NOW NOTHING IS ARMED, which is what makes no packet being
	 * dropped a property of the code rather than a hope.
	 * ==================================================================
	 *
	 * With the ring full, arming would mean taking in bytes that would
	 * have to be thrown away on arrival. The engine is left idle instead:
	 * the controller is already held off, it waits, and the exchange does
	 * not happen until the consumer has made room.
	 */
	CHECK(a.park == 1u,
	      "a full ring parks the engine rather than arming it at a slot in "
	      "use");

	/*
	 * A COMPLETION INTO A FULL RING PUBLISHES NOTHING. Getting here needs
	 * the controller to transfer while held off, which it does not do -
	 * this case exists so that the code path which would otherwise
	 * overwrite a slot in use is covered rather than merely argued about.
	 */
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, &a) == X8H7X_NO_SLOT,
	      "a completion into a full ring publishes nothing");
	CHECK(x.rx_filled == 4u,
	      "and the queue still holds exactly what it held");
	CHECK(x.stats.exchanges == 5u,
	      "the exchange still happened on the wire, so it is still counted "
	      "as one - which is what leaves `exchanges` ahead of the "
	      "consumer's passes and makes the loss visible without a counter "
	      "for it");
	CHECK(a.rx_buf == 0u,
	      "the engine is re-armed into the same slot, so the next loss is "
	      "counted again rather than being absorbed");
	CHECK(x8h7x_rx_depth(&x, 2u) == 0,
	      "and the depth cannot be changed while slots are outstanding");

	/* The queue survived the loss intact and in order: four exchanges
	 * went in, four come out, oldest first. */
	for (unsigned i = 0u; i < 4u; i++) {
		CHECK(x8h7x_rx_take(&x, &slot) == 1, "a filled slot is taken");
		CHECK(slot == (uint8_t)i, "in the order they arrived");
		CHECK(x8h7x_rx_take(&x, &slot) == 0,
		      "and only one at a time, because the consumer parses in "
		      "place");
		x8h7x_rx_release(&x);
	}
	CHECK(x8h7x_rx_pending(&x) == 0, "which empties the ring");
	CHECK(x8h7x_rx_free(&x) == 4u, "and frees every slot");
	CHECK(x8h7x_rx_hold(&x) == 0, "so the hold-off clears");

	/* And the engine can be armed again, which is what the consumer does
	 * the moment it frees a slot - the other half of the park, and the
	 * reason an unarmed engine is back pressure rather than a wedge. */
	x8h7x_rearm(&x, &a);
	CHECK(a.park == 0u, "a drained ring arms rather than parks");
	CHECK(a.rx_buf == 0u, "at the slot the engine was left pointing at");

	/*
	 * A SLOT BEING PARSED IS STILL IN USE. Counting it free is what would
	 * let the engine be armed into the buffer the parser is reading, and
	 * the corruption would arrive after the check field was computed over
	 * it - so nothing on the wire would be wrong and the subframes handed
	 * up would be nonsense.
	 */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_rx_depth(&x, 2u) == 1, "at the minimum depth");
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, &a) == X8H7X_TAKEN,
	      "one exchange arrives");
	CHECK(x8h7x_rx_take(&x, &slot) == 1, "the consumer takes it");
	CHECK(x8h7x_rx_free(&x) == 1u,
	      "and the slot it is parsing is still counted in use");
	CHECK(x8h7x_rx_hold(&x) == 1, "so the controller is held off");
	/* AT THE MINIMUM DEPTH THE HOLD-OFF AND THE PARK ARRIVE TOGETHER, and
	 * that is the honest cost of running at the ceiling: one exchange may
	 * be in flight, the slot being parsed is the only other one, so the
	 * link is paced by the consumer every single exchange. Depth is what
	 * buys the slack, and the arena gives more of it at every length below
	 * the largest. */
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, &a) == X8H7X_TAKEN,
	      "the in-flight exchange lands");
	CHECK(a.park == 1u, "and leaves nothing armed");
	x8h7x_rx_release(&x);
	CHECK(x8h7x_rx_free(&x) == 1u, "releasing the parsed slot frees it");
	x8h7x_rearm(&x, &a);
	CHECK(a.park == 0u, "which is enough to arm again");
	CHECK(x8h7x_rx_hold(&x) == 1,
	      "while still holding the controller off, because one free slot is "
	      "the one the armed exchange will use");

	/* A short exchange touches the ring not at all: nothing was handed
	 * up, so no slot was consumed and none is waiting. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_exchange_done(&x, 7u, &a) == X8H7X_SHORT, "short");
	CHECK(x8h7x_rx_pending(&x) == 0, "a short exchange fills no slot");
	CHECK(a.rx_buf == 0u, "and leaves the engine on the same one");
	CHECK(x8h7x_rx_free(&x) == (uint8_t)X8H7X_RX_DEPTH_MIN,
	      "so every slot is still free");

	CHECK(x8h7x_rx_depth(NULL, 4u) == 0, "a null machine takes no depth");
	CHECK(x8h7x_rx_free(NULL) == 0u, "and has no free slots");
	CHECK(x8h7x_rx_hold(NULL) == 1,
	      "and holds off, because a machine that cannot be asked is not a "
	      "machine with room");
	CHECK(x8h7x_rx_pending(NULL) == 0, "and nothing pending");
	CHECK(x8h7x_rx_take(NULL, &slot) == 0, "and nothing to take");
	CHECK(x8h7x_rx_take(&x, NULL) == 0, "nor anywhere to report it");
	x8h7x_rx_release(NULL);

	CHECK(x8h7x_set_exchange(NULL, 1024u) == 0, "a null machine refuses");
	CHECK(x8h7x_exchange_words(NULL) == 0u, "a null machine has no length");
	CHECK(x8h7x_note_invalid(NULL) == 0, "a null machine does not revert");

	/* Null arguments are survivable, because this runs in an interrupt
	 * and a fault there takes the link with it. */
	CHECK(x8h7x_exchange_done(NULL, X8H7X_EXCHANGE_WORDS, &a) == 0,
	      "a null machine returns 0");
	CHECK(x8h7x_exchange_done(&x, X8H7X_EXCHANGE_WORDS - 1u, NULL) == 0,
	      "a null arm returns 0");
	CHECK(x8h7x_tx_claim(NULL, &slot) == 0, "a null machine claims nothing");
	CHECK(x8h7x_tx_claim(&x, NULL) == 0, "nor anywhere to report it");
	CHECK(x8h7x_tx_free(NULL) == 0u, "and has no free outgoing slots");
	CHECK(x8h7x_tx_depth(NULL, 4u) == 0, "and takes no depth");
	x8h7x_tx_built(NULL);

	/*
	 * ==================================================================
	 * FORMAT S AND THE HUNT. See docs/STOCK_STARTUP.md.
	 * ==================================================================
	 */
	CHECK(X8H7X_EXCHANGE_WORDS == X8H7X_EXCHANGE_FALLBACK,
	      "the boot length is the fallback, the only length format S has");

	x8h7x_init(&x, &a);
	CHECK(a.format == X8H7X_FORMAT_S && x8h7x_format(&x) == X8H7X_FORMAT_S,
	      "the boot format is the stock driver's");
	CHECK(a.len_frames == X8H7_FALLBACK_BYTES,
	      "armed for every byte of the fallback, with no check word left out");
	CHECK(x8h7x_exchange_done(&x, (uint16_t)(X8H7_FALLBACK_BYTES - 1u), &a)
	      == X8H7X_SHORT, "a byte short is short in format S");
	CHECK(done_stock(&x, &a) == X8H7X_TAKEN, "every byte is complete");
	CHECK(x8h7x_set_exchange(&x, 256u) == 0,
	      "MUST REFUSE a length in format S, which has no check field");

	/* A run short of the limit, then a valid exchange, restarts it. */
	for (rc = 0; rc < (int)X8H7X_IDLE_LIMIT - 1; rc++) {
		(void)x8h7x_note_invalid(&x);
	}
	x8h7x_note_valid(&x);
	for (rc = 0; rc < (int)X8H7X_IDLE_LIMIT - 1; rc++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(done_stock(&x, &a) == X8H7X_TAKEN && a.format == X8H7X_FORMAT_S,
	      "a valid exchange restarts the run, so two short runs switch nothing");

	/* The limit, at the fallback length: the format switches, not the
	 * length, and the exchange already armed completes in the old one. */
	CHECK(x8h7x_note_invalid(&x) == 0,
	      "reaching the limit in format S is not a length revert");
	CHECK(x.stats.reverts == 0u, "and is not counted as one");
	CHECK(x8h7x_set_exchange(&x, 256u) == 0,
	      "MUST REFUSE a length while a switch is staged");
	CHECK(done_stock(&x, &a) == X8H7X_TAKEN,
	      "the exchange in flight completes in format S");
	CHECK(a.format == X8H7X_FORMAT_P &&
	      a.len_frames == X8H7X_EXCHANGE_FALLBACK - 1u,
	      "and the next is armed in format P, one word short for the check");
	CHECK(x.stats.to_project == 1u && x.stats.to_stock == 0u,
	      "counted once, in that direction");
	CHECK(done_drained(&x, X8H7X_EXCHANGE_FALLBACK, &a) == X8H7X_TAKEN,
	      "format P completes on its own count");
	CHECK(x8h7x_set_exchange(&x, 256u) == 1,
	      "and a length may be negotiated again");

	/* The other way, from format P at the fallback. */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	for (rc = 0; rc < (int)X8H7X_IDLE_LIMIT; rc++) {
		CHECK(x8h7x_note_invalid(&x) == 0,
		      "at the fallback length no run is a length revert");
	}
	CHECK(done_drained(&x, X8H7X_EXCHANGE_FALLBACK, &a) == X8H7X_TAKEN,
	      "the exchange in flight completes in format P");
	CHECK(a.format == X8H7X_FORMAT_S && a.len_frames == X8H7_FALLBACK_BYTES,
	      "and the next is armed in format S");
	CHECK(x.stats.to_stock == 1u && x.stats.reverts == 0u,
	      "counted as a format switch, not a revert");

	/*
	 * THE LADDER: a long length reverts to the fallback in format P first,
	 * and only a run there switches to format S. The fallback is applied
	 * with a settling window, which forgives that many failures first.
	 */
	x8h7x_init_as(&x, &a, X8H7X_FORMAT_P);
	CHECK(x8h7x_set_exchange(&x, 256u) == 1, "command 1024 bytes");
	(void)done_drained(&x, X8H7X_EXCHANGE_FALLBACK, &a);
	(void)done_drained(&x, X8H7X_EXCHANGE_FALLBACK, &a);
	CHECK(a.len_frames == 256u - 1u && a.format == X8H7X_FORMAT_P,
	      "it comes into force in format P");
	x8h7x_note_valid(&x);
	for (rc = 0; rc < (int)X8H7X_IDLE_LIMIT - 1; rc++) {
		(void)x8h7x_note_invalid(&x);
	}
	CHECK(x8h7x_note_invalid(&x) == 1, "a run at 1024 reverts the length");
	(void)done_drained(&x, 256u, &a);
	CHECK(a.format == X8H7X_FORMAT_P &&
	      a.len_frames == X8H7X_EXCHANGE_FALLBACK - 1u,
	      "to the fallback, still in format P");
	for (rc = 0;
	     rc < (int)(X8H7X_SETTLE_LIMIT + X8H7X_IDLE_LIMIT); rc++) {
		(void)x8h7x_note_invalid(&x);
	}
	(void)done_drained(&x, X8H7X_EXCHANGE_FALLBACK, &a);
	CHECK(a.format == X8H7X_FORMAT_S && x.stats.reverts == 1u &&
	      x.stats.to_stock == 1u,
	      "and a run there, after the window, switches to format S");

	CHECK(x8h7x_format(NULL) == X8H7X_FORMAT_P,
	      "a null machine reports format P");

	return 0;
}
