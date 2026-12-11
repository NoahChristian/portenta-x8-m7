/*
 * The transport's thread: it parses what arrived, builds what goes out,
 * and detects and clears stalls. Split from x8h7_slave.c.
 *
 * SPDX-License-Identifier: MIT
 *
 * See docs/notes/m7/x8h7_slave.md, "Transport design and history".
 */

#include "x8h7_slave_priv.h"
#include "wdog.h"

/*
 * THE FALL, FROM THE THREAD, WHICH IS THE ONLY PLACE IT CAN BE TAKEN. The
 * thread is what empties the ring, so it can observe it empty: immediately
 * after its own release, before it claims a slot to build into.
 *
 * BOTH INDICES MUST ALREADY BE ZERO. Slot 0 is the one slot a carve does not
 * move, so an exchange in flight into slot 0 is untouched; in flight into any
 * other slot it would land at an address the ring no longer uses. The test and
 * the carve are under one lock. A pass that finds the indices elsewhere just
 * tries again and is not counted as deferred.
 *
 * See docs/notes/m7/x8h7_slave.md, "Falls taken from the thread".
 */
static void recarve_fall(void)
{
	unsigned int key;
	uint32_t want;

	/* Cheap, outside the lock: nothing to do on all but a few passes. */
	want = (uint32_t)x8h7x_exchange_words(&xchg) * X8H7_WORD_BYTES;
	if (want == 0u || want == rx_carved_for) {
		return;
	}

	key = irq_lock();
	if (xchg.rx_filled == 0u && xchg.rx_parsing == 0u &&
	    xchg.rx_slot == 0u &&
	    xchg.tx_full == 0u && xchg.tx_slot == 0u) {
		recarve_for_length(1);
	}
	irq_unlock(key);
}

/* -------------------------------------------------------- the request line */

static void request_release(void)
{
#if HAVE_REQ_LINE
	gpio_pin_set_dt(&req_line, 0);
#endif
}

static void request_assert(void)
{
#if HAVE_REQ_LINE
	/*
	 * A deliberate falling edge. The controller's interrupt is edge
	 * triggered - `/proc/interrupts` reports `Edge` for it, overriding
	 * what the host device tree says - so asserting a line that is
	 * already asserted produces nothing at all.
	 */
	gpio_pin_set_dt(&req_line, 0);
	k_busy_wait(1);
	gpio_pin_set_dt(&req_line, 1);
#endif
}

/* ------------------------------------------------------------- the thread */

/*
 * THE STACK GOES IN THE TIGHTLY-COUPLED MEMORY TOO, because every local in the
 * framer's loop lives here.
 *
 * Z_KERNEL_STACK_DEFINE_IN, because K_THREAD_STACK_DEFINE takes no section and
 * Z_THREAD_STACK_DEFINE_IN exists only with CONFIG_USERSPACE. Without
 * userspace a thread stack and a kernel stack are the same object.
 *
 * NOINIT, not bss: a stack has nothing to initialize.
 *
 * See docs/notes/m7/x8h7_slave.md, "The thread stack".
 */
Z_KERNEL_STACK_DEFINE_IN(slave_stack, SLAVE_STACK,
				__attribute__((section(".dtcm_noinit"))));
struct k_thread slave_thread;

/*
 * Build a superframe into a buffer set and declare the maximum payload.
 *
 * THE DECLARED LENGTH IS ALWAYS THE MAXIMUM, which is what keeps every
 * exchange the same size, so the next one can be armed without reading the
 * bytes that just arrived. The subframes are self-delimiting, so the trailing
 * zeros are simply not subframes.
 */
uint16_t build_into(uint8_t which)
{
	size_t total;
	uint16_t payload;
	/*
	 * THREE LENGTHS, AND THIS FUNCTION NEEDS TWO OF THEM IN BYTES.
	 * `x8h7x_exchange_words` reports the transferred length in WORDS. The
	 * builder writes bytes and must not write into the last word, which is
	 * the check field the peripheral fills from its own register.
	 *
	 * 32 BITS, because at the 16384-word ceiling the length is 65536
	 * bytes, which is 0 in 16 bits.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Lengths in the builder".
	 */
	uint32_t in_force = (uint32_t)x8h7x_exchange_words(&xchg)
			    * X8H7_WORD_BYTES;
	uint32_t region;

	/*
	 * A LENGTH THAT CANNOT HOLD A HEADER AND A CHECK WORD IS NOT A LENGTH,
	 * AND THIS IS REACHED AT EVERY STARTUP.
	 *
	 * `build_into(0)` runs one line before `x8h7x_init`, because init arms
	 * the peripheral and slot 0 must already carry a superframe. The
	 * transport then reports 0 words, so the region below would underflow.
	 * The guard is explicit: the buffers are zeroed bss, so a header
	 * declaring no payload is a complete empty superframe for this one
	 * call.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The startup build".
	 */
	if (in_force < (uint32_t)(X8H7_HDR_BYTES + X8H7_CHECK_BYTES)) {
		build_unsized_n++;
		x8h7_write_header(tx_slot_at[which], 0u);
		return 0u;
	}

	region = in_force - X8H7_HDR_BYTES - X8H7_CHECK_BYTES;

	/*
	 * THE CAPACITY IS THE LENGTH IN FORCE, and passing it here is what
	 * makes the whole builder follow a negotiated length without any
	 * change of its own. Both limits it applies - the declared cap and
	 * the room in the buffer - resolve to this number, because the
	 * declared cap is now the build's ceiling and is therefore the looser
	 * of the two. See the minimum taken in x8h7_room.
	 */
	/* The region, not the transferred length: the builder must stop short
	 * of the check word. */
	total = x8h7_build_outgoing(tx_slot_at[which],
				    (size_t)region + X8H7_HDR_BYTES);
	if (total < X8H7_HDR_BYTES) {
		total = X8H7_HDR_BYTES;
	}
	payload = (uint16_t)(total - X8H7_HDR_BYTES);

	/*
	 * Clear the rest of the region so no previous exchange's bytes are
	 * clocked out behind this one's subframes.
	 *
	 * BOUNDED BY THE LENGTH IN FORCE, not by the buffer. The buffers are
	 * sized for the maximum, so clearing to their end would write up to
	 * 64 KB after every exchange - work proportional to the largest length
	 * the build allows rather than to the one being clocked. Bytes past
	 * the length in force are never clocked, so their contents cannot
	 * reach the other side.
	 */
	/*
	 * THIS ONE CALL IS THE MEASURED PER-BYTE COST OF A BUILD, and the
	 * reason m7/prj.conf asks for speed over size. A hand-written
	 * word-wide fill does not help: the compiler recognizes it and turns
	 * it back into `memset`.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The cost of clearing the region".
	 */
	if (payload < region) {
		memset(tx_slot_at[which] + X8H7_HDR_BYTES + payload, 0,
		       (size_t)(region - payload));
	}

	/*
	 * DECLARE WHAT WAS BUILT, NOT THE MAXIMUM. The arming uses the
	 * peripheral's transfer size, which is constant regardless; the
	 * declared length only tells the other end how many payload bytes to
	 * parse. The driver at the other end also bounds the declared size
	 * below the full region, so declaring the maximum makes every frame
	 * illegal there.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Declaring what was built".
	 */
	x8h7_write_header(tx_slot_at[which], payload);

	/* NO FLUSH: the outgoing buffer is uncached, for the measured reason
	 * beside its declaration. */

	/* Recorded so the request line can be held until this actually goes
	 * out, and returned for the caller's convenience. */
	tx_payload[which] = payload;
	return payload;
}

/*
 * Is any outgoing slot still holding payload that has not been clocked out?
 *
 * EVERY SLOT, NOT THE TWO THERE USED TO BE. With a ring the producer can be
 * several superframes ahead, and the request line has to stay asserted until
 * the LAST of them has gone out - not until the first has. Asking about two
 * slots on a ring of four would drop the line with payload still queued, and
 * the reader waiting for it would time out on a link that was working.
 */
static inline int tx_waiting(void)
{
	uint8_t i;

	for (i = 0u; i < X8H7X_RX_DEPTH_MAX; i++) {
		if (tx_payload[i] != 0u) {
			return 1;
		}
	}
	return 0;
}

/*
 * The thread's way into the exchange state machine, with interrupts held off.
 * `x8h7x_exchange_done` takes no lock, but the thread touches the same struct:
 * `pending_bytes` and `pending_delay` are written here and cleared in the
 * completion handler, and `idle_run` is a read-modify-write here. Unlocked, a
 * completion can drop a staged fallback while the revert stays counted. The
 * sections are a handful of stores, so the lock is cheap.
 *
 * See docs/notes/m7/x8h7_slave.md, "Locking the thread's calls".
 */
/*
 * ==========================================================================
 * ASKING FOR EXCHANGES WHILE THE FORMAT IS IN DOUBT.
 * ==========================================================================
 *
 * The format hunt advances only on exchanges, and a driver speaking the
 * other format clocks only when asked or when it has something to send. So
 * after an invalid exchange this side asks for the next one.
 *
 * BOUNDED, because with nothing on the other end that either format
 * satisfies - a wrong clock, or a driver that answers every request - the
 * asking would never stop. The budget covers a settling window and the
 * runs to switch both ways twice, and a valid exchange refills it.
 *
 * See docs/STOCK_STARTUP.md.
 */
#define HUNT_BUDGET (2u * (X8H7X_SETTLE_LIMIT + 2u * X8H7X_IDLE_LIMIT))

uint32_t stock_invalid_n;
uint32_t hunt_solicits_n;
static uint32_t hunt_budget = HUNT_BUDGET;
static bool hunt_due;
static uint32_t seen_to_project;

static void xchg_note_valid(void)
{
	unsigned int key = irq_lock();

	hunt_budget = HUNT_BUDGET;

	x8h7x_note_valid(&xchg);
	/*
	 * AND THE FROZEN RUN ENDS HERE, for the same reason the settling window
	 * does: a valid exchange is proof the controller is clocking the length
	 * this side is armed for, so whatever the recoveries before it were
	 * chasing is over. This is the ONLY thing that clears these, which is
	 * what makes them a measure of how long the link has been getting
	 * nowhere - an arming clears `stall_frozen_passes` instead.
	 */
	stall_stops = 0u;
	stall_gave_up = 0u;
	irq_unlock(key);
}

static void xchg_note_invalid(void)
{
	unsigned int key = irq_lock();

	(void)x8h7x_note_invalid(&xchg);
	irq_unlock(key);

	if (hunt_budget != 0u) {
		hunt_budget--;
		hunt_due = true;
	}
}

static int xchg_set_exchange(uint16_t n)
{
	unsigned int key = irq_lock();
	int rc = x8h7x_set_exchange(&xchg, n);

	irq_unlock(key);
	return rc;
}

/*
 * ==========================================================================
 * THE CONSUMER'S SIDE OF THE RING, locked against the completion handler.
 * ==========================================================================
 *
 * THE LOCK IS WHAT MAKES THE DEPTH REAL. These three touch the same indices
 * the completion handler does; unlocked, a take racing a completion could
 * leave the engine armed into the slot being parsed, which is the hazard the
 * ring exists to remove. The handoff this replaces needed no lock and bought
 * that with a counter it admitted was approximate.
 */
static int xchg_rx_pending(void)
{
	unsigned int key = irq_lock();
	int n = x8h7x_rx_pending(&xchg);

	irq_unlock(key);
	return n;
}

static int xchg_rx_take(uint8_t *slot, uint16_t *len, uint8_t *bad,
			uint8_t *fmt)
{
	unsigned int key = irq_lock();
	int got = x8h7x_rx_take(&xchg, slot);

	if (got) {
		/* Read under the same lock as the take, so the descriptor
		 * cannot be the next exchange's by the time it is used. */
		*len = rx_len_of[*slot];
		*bad = rx_bad_of[*slot];
		*fmt = rx_fmt_of[*slot];
	}
	irq_unlock(key);
	return got;
}

static void xchg_rx_release(void)
{
	unsigned int key = irq_lock();

	x8h7x_rx_release(&xchg);

	/*
	 * ARM THE ENGINE IF IT WAS PARKED, and this is the other half of the
	 * park: the consumer is what makes a slot free, so the consumer is
	 * what starts the link again.
	 *
	 * WITHOUT THIS THE LINK WOULD STOP FOR GOOD. Nothing else arms the
	 * engine, because the only thing that does is a completion and there
	 * can be no completion while nothing is armed. That is the one way an
	 * unarmed engine could be a wedge rather than back pressure, and it is
	 * closed here rather than by the stall timeout - a recovery that takes
	 * 50 milliseconds to notice is not back pressure, it is an outage.
	 */
	if (rx_parked) {
		struct x8h7x_arm again;

		x8h7x_rearm(&xchg, &again);
		arm_or_park(&again);
	}

	/*
	 * AND LET THE CONTROLLER GO, if the slot just freed was the one the
	 * ring was short of. Held under the same lock as the release because
	 * the completion handler asserts the same line: clearing it outside
	 * the lock could drop a hold-off that a completion raised in between,
	 * and the exchange it was meant to stop would be the one that arrives
	 * with nowhere to go.
	 */
	if (flow_held && !x8h7x_rx_hold(&xchg)) {
		flow_held = 0u;
		/* NOT WHILE A COMMANDED HOLD IS IN FORCE. The ring has room
		 * either way, but dropping the line here would end a
		 * deliberate hold early and the test watching for it would
		 * see nothing. */
		if (!flow_hold_active) {
			gpio_pin_set_dt(&flow_line, 0);
		}
	}
	irq_unlock(key);
}

/*
 * THE STALL PATH, the only thing that can recover a link whose exchanges have
 * stopped rather than gone wrong. Armed for more frames than the controller
 * clocks, the peripheral waits with no end-of-transfer, so nothing that counts
 * completions sees it, and it cannot ask for clocks.
 *
 * The slave-select edge count cannot tell a stall from a quiet link. The
 * outstanding-frame count, sampled twice, can:
 *
 *   remaining == armed, twice      a quiet link. Leave it alone.
 *   remaining falling              frames are moving. Never touch this.
 *   remaining < armed, unchanged   the clock stopped. Confirmed stall.
 *
 * See docs/notes/m7/x8h7_slave.md, "The stall path".
 */
#define X8H7_STALL_MS      50
#define X8H7_STALL_SETTLE_US 200

/*
 * HOW LONG A FROZEN OUTSTANDING COUNT IS GIVEN BEFORE IT IS CALLED A STOP.
 *
 * THE BOUND IS PROGRESS, NOT TIME. A refill pause ends by itself, so the
 * question is whether the count has moved since the last poll. Polls are 50
 * milliseconds apart, so eight with no movement is far beyond any queue refill
 * at any clock this link runs.
 *
 * Recovery here is decoupled from the settling window: a frozen count re-arms
 * and asks for a clock, and the length is abandoned only after a run of
 * recoveries with no valid exchange. See X8H7_STALL_GIVEUP.
 *
 * See docs/notes/m7/x8h7_slave.md, "The frozen-count limit".
 */
#ifndef X8H7_STALL_FROZEN_LIMIT
#define X8H7_STALL_FROZEN_LIMIT 8u
#endif

/*
 * THE SAME TEST WHILE THE CONTROLLER STILL HOLDS THE TRANSFER, waiting
 * twenty-five times as long because being wrong here destroys an exchange.
 * Chip select asserted means the exchange is LIVE, and re-arming would stop
 * the transmit engine while the controller is still clocking. Two hundred
 * polls is about ten seconds.
 *
 * See docs/notes/m7/x8h7_slave.md, "The stranded limit".
 */
#ifndef X8H7_STALL_STRANDED_LIMIT
#define X8H7_STALL_STRANDED_LIMIT 200u
#endif

/*
 * HOW MANY DECLARED STOPS BEFORE THE LENGTH ITSELF IS ABANDONED. Counted in
 * STOPS, see `stall_stops`, never in polls. The limit separates a length
 * change, which produces one or two stops, from a length the other end never
 * follows to, which produces them without end.
 *
 * `x8h7x_note_stopped` IS CALLED EXACTLY ONCE PER RUN, which is what keeps the
 * settling window intact.
 *
 * See docs/notes/m7/x8h7_slave.md, "The give-up limit".
 */
#ifndef X8H7_STALL_GIVEUP
#define X8H7_STALL_GIVEUP 8u
#endif

/*
 * AND THE LAST RESORT, because the fallback is not guaranteed to reach the
 * other end either. After this many unproductive recoveries the part may
 * restart, leaving the reason in a register the reset does not clear (see
 * X8H7_WEDGE_RESTART). Twenty-four declared stops, three times the fallback
 * limit, so every cheaper repair runs first. A commanded hold is exempt,
 * because back pressure has no deadline.
 *
 * See docs/notes/m7/x8h7_slave.md, "The wedge limit".
 */
#ifndef X8H7_WEDGE_LIMIT
#define X8H7_WEDGE_LIMIT 24u
#endif

/*
 * X8H7_WEDGE_RESTART - WITHDRAWN, AND LEFT AS A SWITCH.
 *
 * THE RESTART IS OFF. The counters above still count, so the condition stays
 * visible; nothing reboots the part. It restarted idle links, and it stays off
 * until it is understood why a frozen count below the armed count is declared
 * on an idle link at all. It is a switch rather than a deletion because the
 * fault it was built for is real.
 *
 * See docs/notes/m7/x8h7_slave.md, "Withdrawing the wedge restart".
 */
#ifndef X8H7_WEDGE_RESTART
#define X8H7_WEDGE_RESTART 0
#endif

uint32_t stalls_n;

/*
 * A BOUND ON HOW LONG THIS SIDE MAY HAVE SOMETHING TO SAY AND BE UNABLE TO SAY
 * IT. The other side owns the clock, so a request line that is down while a
 * reply waits leaves this side mute while the link looks perfect.
 *
 * Counted in X8H7_STALL_MS wake-ups: 200 is about ten seconds. Past it the
 * part restarts, because being mute cannot be inspected from inside. The
 * reason is stored where a reset cannot reach it; see bootepoch.h.
 *
 * See docs/notes/m7/x8h7_slave.md, "The mute limit".
 */
#ifndef X8H7_MUTE_LIMIT
#define X8H7_MUTE_LIMIT    200u
#endif

static uint32_t mute_passes;

/*
 * Leave a note saying why, then restart.
 *
 * The note goes in a register the reset does not clear, so the part can say
 * what happened once it is talking again - which is the only way a fault in
 * the outgoing direction ever gets to explain itself. See bootepoch.h.
 *
 * `sys_reboot` rather than an attempt to unwedge whatever is stuck: being
 * mute cannot be inspected from inside, because every counter that would
 * identify the stuck queue is published by a verb and a verb cannot be
 * answered. A restart returns the part to a state that is known, costs about
 * a second of traffic, and is counted at both ends.
 */
static void mute_restart(void)
{
	bootepoch_set_reason(BOOTEPOCH_REASON_MUTE);
	sys_reboot(SYS_REBOOT_COLD);
}

/*
 * Why the thread has been woken by its timeout rather than by a completion.
 *
 * TWO FAULTS NEED RECOVERING AND THEY LOOK NOTHING ALIKE. One is an exchange
 * that began and stopped; the other is a peripheral that was never armed,
 * which is what an arming that failed leaves behind - and an arming can fail
 * precisely when a length has just changed, because that is when it is
 * reprogrammed. In that state `sizes_taken` has already counted the new
 * length as adopted while nothing is armed to use it, so the counters report
 * a successful change and the link is silent forever.
 */
enum stall_reason {
	STALL_NONE = 0,   /* quiet, or frames still moving: leave it alone */
	STALL_STOPPED,    /* part of an exchange arrived, then the clock stopped */
	STALL_UNARMED,    /* nothing is armed at all; an arming failed */
};

static enum stall_reason stall_reason(void)
{
	SPI_TypeDef *spi = SPI_REG;
	uint16_t armed = (uint16_t)LL_SPI_GetTransferSize(spi);
	uint16_t first;
	uint16_t second;
	uint32_t limit;
	int paused;

	/*
	 * A PARKED ENGINE IS NOT A FAULT, AND MUST NOT BE RECOVERED FROM.
	 * Nothing is armed because this side chose not to arm it, so the test
	 * below would read it as an arming that failed and re-arm - into the
	 * slot the consumer is holding, which is the exact hazard the park
	 * exists to prevent. The consumer arms it when it frees a slot.
	 *
	 * It is also a state this thread should not be able to observe: the
	 * consumer unparks at the end of every pass, so a park lasts from one
	 * completion to the end of the pass servicing it. The check is here
	 * because being wrong about that costs a corrupted buffer rather than
	 * a missed diagnosis.
	 */
	if (rx_parked) {
		stall_frozen_passes = 0u;
		stall_last_valid = 0u;
		return STALL_NONE;
	}

	/*
	 * Nothing armed, and the thread has not been woken for the whole
	 * timeout. In normal running a transfer size is always programmed,
	 * because the completion handler arms the next exchange before it
	 * wakes anyone - so zero here, with no completions arriving, is an
	 * arming that did not finish.
	 */
	if (armed == 0u) {
		stall_frozen_passes = 0u;
		stall_last_valid = 0u;
		return STALL_UNARMED;
	}

	first = (uint16_t)LL_SPI_GetRemainingDataFrames(spi);

	/*
	 * ONE, NOT ZERO, IS THE FLOOR THIS COUNT REACHES WHEN IT FINISHES.
	 * With the check field enabled the outstanding count stops at one,
	 * because the last frame is the check unit's. `SR.CTSIZE` describes
	 * the current transfer only, and no in-progress signal is available to
	 * a peripheral.
	 *
	 * ACCEPTED COST: a genuine stall with exactly one frame outstanding is
	 * read as finished and will not be recovered.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The outstanding count's floor".
	 */
	if (first <= 1u || first >= armed) {
		/*
		 * Already finished, or nothing clocked into this exchange
		 * yet. The second is an idle link - the controller has not
		 * asked for anything - which is not a fault and must not be
		 * driven to the fallback.
		 *
		 * THE RUN IS RESET, so a quiet patch between two frozen
		 * stretches does not accumulate toward abandoning the
		 * length. The run has to mean "consecutive", or a link that
		 * is merely idle for long stretches would reach the limit
		 * eventually and revert a length nothing was wrong with.
		 */
		stall_frozen_passes = 0u;
		stall_last_valid = 0u;
		return STALL_NONE;
	}

	k_busy_wait(X8H7_STALL_SETTLE_US);
	second = (uint16_t)LL_SPI_GetRemainingDataFrames(spi);

	/* Still falling means frames are moving, and that is the one state
	 * this must never touch. At the slowest clock this link runs, 200
	 * microseconds is several frames, so an unchanged count is a stopped
	 * one rather than a slow one. */
	if (second != first) {
		return STALL_NONE;
	}

	/*
	 * AN UNCHANGED COUNT IS NOT ENOUGH, AND CHIP SELECT IS WHAT DECIDES.
	 *
	 * Released partway: the controller ABANDONED the exchange and the
	 * peripheral is stranded, so re-arming is the recovery. Still
	 * asserted: the controller PAUSED to refill its queue, and re-arming
	 * would call dma_reload under a live transfer and destroy it.
	 *
	 * THE LEVEL CHOOSES THE BOUND, NOT WHETHER TO ACT: released, 8 frozen
	 * polls (400 ms); asserted, 200 polls (10 s).
	 *
	 * READ RAW, AND LOW IS ASSERTED. This pin never goes through
	 * `gpio_pin_configure`, so Zephyr does not apply its active-low flag.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Chip select decides the bound".
	 */
	paused = (gpio_pin_get_raw(nss.port, nss.pin) == 0);
	if (paused) {
		stall_paused_n++;
	}

	/*
	 * THE SAME COUNT AS LAST POLL, OR A FRESH OBSERVATION. `stall_last_valid`
	 * distinguishes "equal to the previous poll" from "there was no previous
	 * poll", which matters on the first frozen pass: without it a zero
	 * `stall_last_remaining` would compare equal to nothing and the run would
	 * start one short.
	 */
	/*
	 * THE ARMED COUNT IS PART OF THE COMPARISON, which is what lets the
	 * arming path leave this alone entirely. A re-arming between two polls
	 * changes the armed value whenever the length changed, and reloads the
	 * outstanding count to it when the length did not - so the only way to
	 * read two polls as one frozen stretch is for the armed count AND the
	 * remaining count both to match, which across a re-arming at the same
	 * length means the exchange has clocked back to the same point. That is
	 * a coincidence worth one extra poll of patience, not a store in the
	 * arming window. See the note in `arm_exchange`.
	 */
	if (stall_last_valid && second == stall_last_remaining &&
	    armed == stall_last_armed) {
		stall_frozen_passes++;
	} else {
		stall_frozen_passes = 1u;
	}
	stall_last_remaining = second;
	stall_last_armed = armed;
	stall_last_valid = 1u;

	limit = paused ? (uint32_t)X8H7_STALL_STRANDED_LIMIT
		       : (uint32_t)X8H7_STALL_FROZEN_LIMIT;
	if (stall_frozen_passes < limit) {
		/*
		 * Not yet. A pause this side must wait out looks exactly like
		 * this for its first few polls, and the cost of being wrong
		 * here is an underrun that destroys a live exchange.
		 */
		return STALL_NONE;
	}

	/*
	 * COUNTED ON THE CROSSING, NOT ON EVERY POLL PAST IT.
	 *
	 * `stall_frozen_passes` keeps climbing once it is over the limit,
	 * because the recovery below re-arms and asks for a clock on every
	 * poll until something valid arrives. Incrementing these there made
	 * them count POLLS while their accessor called them exchanges: a first
	 * reading of this build showed `stall_frozen 296` where 24 short
	 * exchanges had happened, and the honest number is the one that can be
	 * compared with those. Equality fires exactly once per frozen run,
	 * because the counter only ever arrives at the limit from below.
	 *
	 * This is the `flow_us` lesson again - a loop count wearing
	 * microseconds, which cost a figure in MEASURED.md a retraction.
	 */
	if (stall_frozen_passes == limit) {
		if (paused) {
			stall_stranded_n++;
		}
		stall_frozen_n++;
	}
	return STALL_STOPPED;
}

/*
 * Whether the controller is part way through clocking an exchange.
 *
 * The same test `stall_reason` uses to tell a finished or unstarted exchange
 * from one with frames still to come: the outstanding count sits at its floor
 * of one when an exchange has finished, and at the armed count before the
 * first frame arrives, so anything strictly between is an exchange under way.
 * A stale count left over from a finished exchange reads one, which is the
 * floor, so a re-arming does not make this report an exchange that is not
 * there.
 *
 * It also reads true for an exchange that has STOPPED part way, which is
 * correct for the one caller: that state belongs to the stall path, and a
 * request edge does nothing for it.
 */
static bool exchange_in_progress(void)
{
	SPI_TypeDef *spi = SPI_REG;
	uint16_t armed_frames = (uint16_t)LL_SPI_GetTransferSize(spi);
	uint16_t left_frames = (uint16_t)LL_SPI_GetRemainingDataFrames(spi);

	return armed_frames != 0u && left_frames > 1u &&
	       left_frames < armed_frames;
}

void slave_loop(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		uint8_t done;
		uint8_t bad;
		uint8_t done_fmt;
		uint16_t done_len;
		uint32_t done_bytes;
		uint16_t built;
		uint16_t their_payload = 0;
		uint32_t work_started;

		/* Every pass, and the wait below is bounded, so a quiet link
		 * still beats. See m7/src/wdog.h. */
		wdog_beat(WDOG_BUS);

		/*
		 * A BOUNDED WAIT, not K_FOREVER, so a link whose exchanges
		 * have stopped is something this thread can notice. See the
		 * stall path above for why no counter of completed exchanges
		 * can see it.
		 *
		 * AND ONLY WHEN THE RING IS EMPTY. The semaphore's limit is
		 * one, so two completions before this thread runs leave one
		 * give absorbed - the ring holds both exchanges and the
		 * doorbell has only rung once. Waiting unconditionally would
		 * leave the second one sitting there until a third exchange
		 * arrived to ring the bell again, which on a link that then
		 * went quiet is a parse that never happens. The ring is the
		 * record; this is only the doorbell.
		 */
		if (!xchg_rx_pending() &&
		    k_sem_take(&exchange_done, K_MSEC(X8H7_STALL_MS)) != 0) {
			unsigned int key;
			struct x8h7x_arm again;
			enum stall_reason why = stall_reason();

			if (why == STALL_NONE) {
				/*
				 * Nothing is wrong: the link is either quiet
				 * or still moving, and both are fine.
				 *
				 * BUT ASK WHETHER THIS SIDE HAS ANYTHING TO
				 * SAY BEFORE GOING BACK TO SLEEP. The other
				 * side owns the clock, and a pass begins only
				 * when an exchange completes, so on a quiet
				 * link a ready reply could otherwise never be
				 * announced. The mute limit bounds it too.
				 *
				 * NOT WHILE AN EXCHANGE IS BEING CLOCKED: one
				 * exchange can outlast this 50 ms wait, and an
				 * edge raised inside it has the controller
				 * clock one exchange more at the old length.
				 * Nothing is lost by waiting.
				 *
				 * See docs/notes/m7/x8h7_slave.md, "Announcing a reply when idle".
				 */
				if (exchange_in_progress()) {
					continue;
				}
				if (tx_waiting() || x8h7_bus_pending() != 0) {
					request_assert();

					/*
					 * A DELIBERATE HOLD IS NOT BEING MUTE,
					 * and the two look identical from
					 * here. The other side waits on a hold
					 * with no deadline, so nothing here
					 * may time out against one. The hold
					 * verb's cap sitting under this limit
					 * is a coincidence, not a reason.
					 *
					 * See docs/notes/m7/x8h7_slave.md, "A hold is not being mute".
					 */
					if (flow_hold_active) {
						mute_passes = 0u;
					} else {
						mute_passes++;
						if (mute_passes >= X8H7_MUTE_LIMIT) {
							mute_restart();
						}
					}
				} else {
					mute_passes = 0u;
				}
				continue;
			}

#if X8H7_ARM_ONCE
			/*
			 * The measurement mode arms once and touches nothing
			 * afterwards. Recovering here would make it measure
			 * this code instead of the peripheral, which is the
			 * one question it exists to answer.
			 */
			stalls_n++;
			continue;
#else
			stalls_n++;

			/*
			 * Interrupts held off across the whole recovery. A
			 * completion arriving midway would arm the next
			 * exchange from the handler while this is arming it
			 * here, and two armings of one peripheral at once
			 * tear down a transfer that is still running, which
			 * leaves the engines reloaded under a live exchange
			 * and nothing crossing afterwards in either
			 * direction.
			 */
			key = irq_lock();
			/*
			 * A STOPPED EXCHANGE MAY MEAN THE LENGTH IS WRONG; a
			 * peripheral never armed says nothing about the
			 * length, so it is re-armed at the length in force.
			 * Either way the verdict goes THROUGH THE POLICY
			 * LAYER, never straight to the fallback, so the
			 * settling window holds.
			 *
			 * ONE VERDICT PER RUN, NOT ONE PER POLL. A stop
			 * re-arms and asks for a clock; the length is judged
			 * only once a RUN of recoveries has produced no valid
			 * exchange. Only a declared stop is counted, never
			 * STALL_UNARMED.
			 *
			 * See docs/notes/m7/x8h7_slave.md, "Recovering from a stop".
			 */
			if (why == STALL_STOPPED) {
				stall_stops++;
			}
			if (why == STALL_STOPPED &&
			    stall_stops >= (uint32_t)X8H7_STALL_GIVEUP &&
			    !stall_gave_up) {
				/* ONCE PER RUN, which `stall_gave_up` is what
				 * makes true: the poll count keeps climbing
				 * after the limit, and a verdict on every poll
				 * past it would spend the settling window the
				 * same way the withdrawn attempt did. */
				stall_gave_up = 1u;
				stall_giveups_n++;
				(void)x8h7x_note_stopped(&xchg);
			}
			x8h7x_rearm(&xchg, &again);
			arm_or_park(&again);
			irq_unlock(key);

			/*
			 * ==================================================
			 * THE LAST RESORT, so a wedge cannot need a reflash.
			 * ==================================================
			 *
			 * The fallback above is this side's half of the repair.
			 * If the controller is itself stuck clocking something
			 * else, no length chosen here produces a valid
			 * exchange, and before this bound the only cure was a
			 * person reflashing the part.
			 *
			 * NOT WHILE A HOLD IS IN FORCE. A commanded hold means
			 * the other side has been told to wait and is waiting,
			 * with no deadline - restarting during one would break
			 * the property the hold exists to test. Exempted
			 * exactly as the mute limit above exempts it.
			 */
			if (flow_hold_active) {
				stall_stops = 0u;
				stall_gave_up = 0u;
			} else if (stall_stops >=
				   (uint32_t)X8H7_WEDGE_LIMIT) {
				/*
				 * COUNTED EITHER WAY, so the condition stays
				 * visible with the restart withdrawn. See
				 * X8H7_WEDGE_RESTART.
				 *
				 * ON THE CROSSING, not on every stop past it.
				 * The first form of this counted each one and
				 * read 15, 46, 76 across eight seconds, which
				 * is a poll rate wearing an event's name -
				 * `flow_us` and `stall_frozen` have both been
				 * that already.
				 */
				if (stall_stops == (uint32_t)X8H7_WEDGE_LIMIT) {
					stall_wedges_n++;
				}
#if X8H7_WEDGE_RESTART
				bootepoch_set_reason(BOOTEPOCH_REASON_WEDGE);
				sys_reboot(SYS_REBOOT_COLD);
#endif
			}

			/*
			 * ASK FOR A CLOCK, because the stall is circular: the
			 * controller clocks when this side requests, and this
			 * side could not request while it was blocked. Re-arming
			 * without asking leaves the peripheral ready and the
			 * link still silent.
			 */
			request_assert();
			continue;
#endif
		}

		/*
		 * From here to the bottom of the loop is the work a completed
		 * exchange costs this thread. The timeout paths above return
		 * by `continue` before this point, so a wait that found
		 * nothing is not counted as work - which is the distinction
		 * that makes the figure a load rather than an uptime.
		 */
		/*
		 * TAKE A SLOT, OR GO ROUND AGAIN. The doorbell can be left set
		 * after the ring was already drained - a give absorbed by the
		 * limit, or a wake for a slot an earlier pass took - and in
		 * that case there is no work, so this must not be counted as a
		 * pass that serviced an exchange.
		 */
		if (!xchg_rx_take(&done, &done_len, &bad, &done_fmt)) {
			/*
			 * A DOORBELL WITH NO EXCHANGE BEHIND IT IS A KICK:
			 * something outside this thread queued an answer -
			 * a bridged peripheral, an interrupt, the M4 - and
			 * rang to say so (x8h7_bus_kick). Ask for a clock
			 * now rather than at the next idle timeout, which is
			 * 50 ms away and half of what the host's converter
			 * read waits. The same guard as the idle path: never
			 * while an exchange is being clocked.
			 */
			if (!exchange_in_progress() && x8h7_bus_pending() != 0) {
				request_assert();
			}
			continue;
		}

		work_started = k_cycle_get_32();
		thread_iters++;

		/*
		 * `done_len` IS IN THE PERIPHERAL'S DATA FRAMES, which are
		 * words in format P and bytes in format S - so the same
		 * 256-byte exchange is 63 in one and 256 in the other. Every
		 * use below that needs bytes takes them from here.
		 */
		done_bytes = (uint32_t)done_len * x8h7x_frame_bytes(done_fmt);

		/*
		 * INVALIDATE WHAT THE ENGINE JUST WROTE, before this core
		 * reads a byte of it. This core never writes the incoming
		 * buffers, so there is no dirty line to lose and invalidating
		 * can only discard a stale one.
		 *
		 * Over the length that was clocked rather than the whole
		 * buffer: at the ceiling that is 64 KB of lines to walk every
		 * exchange, which would spend most of what the cache was
		 * added to save.
		 */
		if (done_bytes > 0u) {
			/*
			 * THIS CALL TAKES BYTES. Invalidating too short a
			 * range leaves the rest of the exchange read from
			 * whatever the cache still held, and nothing on this
			 * core reads an exchange end to end to notice - except
			 * the format S test below, which reads every byte.
			 *
			 * See docs/notes/m7/x8h7_slave.md, "Invalidating in bytes".
			 */
			sys_cache_data_invd_range(
				rx_slot_at[done],
				ROUND_UP(done_bytes, XCHG_LINE));
		}

		/*
		 * THE SLOT IS NOT FREED UNTIL THE PARSE IS DONE, at the bottom
		 * of this pass. A slot is in use while it is being parsed, and
		 * the controller is held off only when the ring is actually
		 * short of one.
		 *
		 * See docs/notes/m7/x8h7_slave.md, "Freeing the slot after the parse".
		 */
		request_release();

		/*
		 * FORMAT S: THE STOCK DRIVER'S FRAME, judged on its structure
		 * because it has no check field - the header, the 248-byte
		 * cap, a walk that ends at the declared size, and a zero tail.
		 * The tail is what keeps format P traffic from passing: its
		 * check word sits in the last four bytes. A failure here feeds
		 * the same run as a failed check field, and a run at the
		 * fallback length switches to format P.
		 *
		 * See docs/STOCK_STARTUP.md, "What counts as valid in format S".
		 */
		if (done_fmt == X8H7X_FORMAT_S) {
			if (x8h7_stock_valid(rx_slot_at[done], done_bytes,
					     &their_payload) != X8H7_OK) {
				stock_invalid_n++;
				xchg_note_invalid();
				goto parsed;
			}
			xchg_note_valid();
			if (their_payload > 0u) {
				uint32_t t0 = k_cycle_get_32();

				x8h7_consume_incoming(
					rx_slot_at[done] + X8H7_HDR_BYTES,
					their_payload);
				cyc_add(&consume_cycles, t0);
			}
			goto parsed;
		}

		/*
		 * A FAILED CHECK FIELD IS COUNTED AND THE PAYLOAD DROPPED.
		 *
		 * Dropped before the header is even read: a four-byte header
		 * guarded by one exclusive-or of its own length will usually
		 * still check out over corrupted bytes, so parsing it would
		 * hand damaged subframes to peripherals that have no check of
		 * their own.
		 */
		if (bad) {
			check_dropped_n++;
			/*
			 * A failed check is the signal the fallback runs on.
			 * It is what a length mismatch looks like from here:
			 * the exchange completed at the length this side
			 * armed, so nothing is short, and the bytes are
			 * nonsense because the other side was clocking a
			 * different number of them.
			 */
			xchg_note_invalid();
			goto parsed;
		}

		/* Parse the header AFTER the fact, off the arming path. */
		if (x8h7_parse_header(rx_slot_at[done], &their_payload,
				      &bus_stats) == X8H7_OK) {
			/*
			 * THE LENGTH THIS EXCHANGE WAS ARMED AT, handed over
			 * with the buffer, NOT the length now in force: the
			 * thread wakes with a staged length already applied
			 * while holding a buffer clocked at the old one.
			 *
			 * `carried` IS IN WORDS, from the transfer-size
			 * register; the region is bytes, four times that less
			 * the header. The check word needs no subtraction,
			 * because the engine never moved it.
			 *
			 * See docs/notes/m7/x8h7_slave.md, "The length a slot was armed at".
			 */
			uint16_t carried = done_len;
			uint16_t region = (uint16_t)
				((uint32_t)carried * X8H7_WORD_BYTES
				 - X8H7_HDR_BYTES);

			if (their_payload > region) {
				/*
				 * REFUSED, NOT CLAMPED, and this is the one
				 * piece of evidence that a length disagreement
				 * exists at all when the check field is off.
				 *
				 * Clamping here marked the exchange valid,
				 * reset the idle run, and handed up a
				 * truncated superframe - so the strongest
				 * available sign of a mismatch was being read
				 * as proof of agreement, and the fallback
				 * could never fire. The controller end has
				 * always refused this case; this side did not.
				 */
				rx_oversize_n++;
				xchg_note_invalid();
				goto parsed;
			}

			/*
			 * A header that parses AND fits what this exchange
			 * carried is the evidence that both ends agree on the
			 * length. An empty payload still counts: the other end
			 * had nothing to say, not nothing to say it with.
			 *
			 * It is not conclusive on its own. Under software
			 * slave-select management a mis-framed link still
			 * presents this side with the controller's genuine
			 * header at offset zero, so this test passes on a link
			 * that is clocking the wrong length. Only the check
			 * field spans the whole exchange. See the note beside
			 * X8H7X_IDLE_LIMIT.
			 */
			xchg_note_valid();

			if (their_payload > 0u) {
				uint32_t t0 = k_cycle_get_32();

				x8h7_consume_incoming(
					rx_slot_at[done] + X8H7_HDR_BYTES,
					their_payload);
				cyc_add(&consume_cycles, t0);
			}
		} else {
			/*
			 * KEEP THE BYTES OF A HEADER THAT WOULD NOT PARSE.
			 * Four bytes separate a framing offset, an unfed
			 * transmit side, corruption on the wire and a clock
			 * problem, where no counter can. The first is kept as
			 * well as the last.
			 *
			 * See docs/notes/m7/x8h7_slave.md, "Keeping a bad header's bytes".
			 */
			const uint8_t *h = rx_slot_at[done];

			bad_hdr_last[0] = h[0];
			bad_hdr_last[1] = h[1];
			bad_hdr_last[2] = h[2];
			bad_hdr_last[3] = h[3];
			/*
			 * `done_len` IS THE LENGTH THIS EXCHANGE WAS
			 * ARMED AT, IN WORDS, handed over with the
			 * buffer - not the length now in force, which
			 * is a different number on every size change
			 * and is the one that would make this
			 * misleading.
			 */
			bad_hdr_last_words = done_len;
			if (bad_hdr_n == 0u) {
				bad_hdr_first[0] = h[0];
				bad_hdr_first[1] = h[1];
				bad_hdr_first[2] = h[2];
				bad_hdr_first[3] = h[3];
				bad_hdr_first_words = done_len;
			}
			bad_hdr_n++;

			xchg_note_invalid();
		}

parsed:
		/*
		 * THE SLOT IS FREE FROM HERE, and this is the one place that
		 * says so - which is why the paths that skip the parse jump to
		 * this label rather than past it. A failed check field and an
		 * oversize header both abandon the payload, and a slot
		 * abandoned is as free as one parsed; leaving either of them to
		 * return without releasing would retire a slot permanently and
		 * the ring would run at a lower depth with nothing saying so.
		 *
		 * It also lets the controller go if this was the slot the ring
		 * was short of - see `xchg_rx_release`, which does both under
		 * one lock.
		 */
		xchg_rx_release();

		/*
		 * THE RING IS AT ITS EMPTIEST HERE, which is the one thing a
		 * falling length needs and the completion handler never has.
		 * Before the claim below, because claiming a slot to build
		 * into is what makes the transmit ring busy again.
		 */
		recarve_fall();

		/*
		 * A SWITCH INTO FORMAT P SENDS THE ANNOUNCEMENT AGAIN, before
		 * the build below so it rides this pass. The one marked due at
		 * boot went out in format S, which this project's driver
		 * cannot read, and it is that driver that needs the epoch. A
		 * driver already holding the epoch ignores a repeat.
		 */
		{
			uint32_t to_p = xchg.stats.to_project;

			if (to_p != seen_to_project) {
				seen_to_project = to_p;
				x8h7_link_now_project();
			}
		}

		/*
		 * BUILD INTO A SLOT THE RING GIVES, and build nothing when it
		 * gives none.
		 *
		 * A refusal here is back pressure on this side's own producer,
		 * and the correct response is to leave the payload queued in
		 * the layers above - the frame queues and the acquisition slot
		 * hold it - and come back next pass. Building anyway, into a
		 * slot that is waiting to be clocked or into the one the engine
		 * is reading, is the transmit twin of receiving into a slot
		 * that has not been parsed.
		 */
		{
			uint8_t fill;
			unsigned int key = irq_lock();
			int got = x8h7x_tx_claim(&xchg, &fill);

			irq_unlock(key);

			if (got) {
				uint32_t t0 = k_cycle_get_32();

				built = build_into(fill);
				cyc_add(&build_cycles, t0);

				/*
				 * Declared only when there is payload, because
				 * an empty frame is not an item of traffic.
				 * The armed slot already holds an empty frame,
				 * since the completion handler zeroes the
				 * header of every slot it finishes. Declaring
				 * an empty one occupies a slot `tx_waiting`
				 * cannot see, and can stop the link.
				 *
				 * See docs/notes/m7/x8h7_slave.md, "Declaring only real payload".
				 */
				if (built > 0u) {
					key = irq_lock();
					x8h7x_tx_built(&xchg);
					irq_unlock(key);
				}
			} else {
				/* Nothing built this pass. `built` must say so,
				 * or the request line would be asserted for a
				 * payload that does not exist yet. */
				built = 0u;
				tx_blocked_n++;
			}
		}

		/*
		 * ASK FOR AN EXCHANGE WHILE ANYTHING IS STILL WAITING TO GO.
		 *
		 * `tx_waiting` covers both buffer sets, which is what matters:
		 * a reply built now is armed for the exchange AFTER the one
		 * already armed, so the line has to stay asserted until it has
		 * actually been clocked rather than until it has been built.
		 *
		 * `built` is folded in so a payload built this pass counts
		 * immediately, without depending on the interrupt that clears
		 * the other set having run yet.
		 */
		if (built > 0u || tx_waiting() || x8h7_bus_pending() != 0) {
			request_assert();
		} else if (hunt_due && !exchange_in_progress()) {
			/* The hunt's request, when nothing else asked. */
			request_assert();
			hunt_solicits_n++;
		}
		hunt_due = false;

		cyc_add(&thread_cycles, work_started);
	}
}
/*
 * Command a new exchange length. Returns 1 if accepted, 0 if refused.
 *
 * THE REPLY GOES OUT AT THE OLD LENGTH, and it has to. The new length is
 * staged and comes into force at the next arming, so the exchange carrying
 * this reply is still the one that was armed when the command arrived. A
 * caller that switches its own length before reading the reply will not get
 * one.
 *
 * WHAT THIS DOES NOT DO IS AGREE WITH THE OTHER END. It changes this side
 * only. If the command never arrives, or its reply is lost and the controller
 * switches anyway, the two ends are clocking different lengths and nothing
 * valid crosses - which is the case the idle run and the fallback exist for,
 * and the reason a reply is not treated as a handshake.
 */
int x8h7_command_exchange(uint16_t n)
{
	/*
	 * A LENGTH THE ARENA CANNOT SERVE IS REFUSED HERE, the only end of the
	 * negotiation that can refuse it for this reason. Today it refuses
	 * nothing; it becomes reachable if the arena shrinks or the minimum
	 * depth grows.
	 *
	 * IT IS A REFUSAL AND NOT A CARVE: this runs inside the parse of the
	 * exchange that carried the command, so a slot is held now. The carve
	 * happens at the arming where the new length comes into force.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Refusing an unservable length".
	 */
	/* `n` is a word count, the arena is bytes, so convert once here. */
	if ((uint32_t)n * X8H7_WORD_BYTES > rx_carved_for &&
	    rx_carve_plan((uint32_t)n * X8H7_WORD_BYTES, NULL) == 0u) {
		return 0;
	}

	/* Through the locked wrapper: this runs on the thread, and the
	 * completion handler can clear the staging it is about to write. */
	return xchg_set_exchange(n);
}
