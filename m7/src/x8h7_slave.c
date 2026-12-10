/*
 * The slave-select edge driven transport.
 *
 * SPDX-License-Identifier: MIT
 *
 * Drives SPI3 and its direct memory access channels directly, because Zephyr's
 * serial peripheral interface API cannot express this protocol. The exchange
 * length is negotiated at runtime, and both ends must agree on it at every
 * instant.
 *
 * PA15 is slave-select for the peripheral AND an interrupt source here.
 * `gpio_pin_configure_dt()` MUST NEVER BE CALLED ON THIS PIN: it re-muxes the
 * pin to a plain input and silently takes slave-select away.
 *
 * The peripheral's end-of-transfer interrupt drives the cycle and only arms
 * and wakes; parsing and building happen on the thread, against the buffer set
 * not being clocked. The slave-select edge only counts.
 *
 * See docs/notes/m7/x8h7_slave.md, "Transport design and history".
 */

#include "x8h7_slave_priv.h"

#if HAVE_REQ_LINE

/* How often this side has told the controller it is not ready, and whether
 * it is saying so now, so the effect of the mechanism is a measurement
 * rather than a claim.
 *
 * NAMED FOR WHAT IT MEANS RATHER THAN FOR THE WIRE. It counted `asserts`,
 * which describes a pin being driven and leaves a reader to work out what
 * that asks for. Holding off is the thing being counted, and the controller
 * side counts the matching pauses. */
uint32_t flow_holdoff_n;
volatile uint8_t flow_held;

/* A deliberate hold, commanded over the link so the controller's side of the
 * mechanism can be seen to fire. Declared here rather than beside
 * `x8h7_flow_hold` below because the thread's release path has to check it:
 * releasing on handoff while a commanded hold is in force would drop the line
 * the test is waiting to observe. */
uint32_t flow_hold_until;
uint8_t flow_hold_active;

#endif

/*
 * THE RESET BIT `arm_exchange` USES AFTER AN OVERRUN NAMES SPI3 BY HAND,
 * because this Zephyr's node for the peripheral carries no `resets`
 * property to take it from. Moved to another instance, the bus would keep
 * this address and the reset would hit a block nothing here uses, while
 * the one in use stayed held - so a move fails the build instead.
 */
BUILD_ASSERT(DT_REG_ADDR(BUS_NODE) == SPI3_BASE,
	     "the overrun recovery resets SPI3 by its clock-controller bit; "
	     "change LL_APB1_GRP1_PERIPH_SPI3 with the bus");

/* ------------------------------------------------------------- buffers */

/*
 * Two sets, so the thread never writes the bytes being clocked. Which of
 * them is cached is decided below.
 */
/*
 * SPLIT, AND THE SPLIT IS MEASURED. The outgoing buffer stays uncached and
 * needs no maintenance; the incoming one is cached and is invalidated before
 * each read. Caching the outgoing side measured slower, because this core
 * writes every byte of it.
 *
 * See docs/notes/m7/x8h7_slave.md, "Split caching, measured".
 */

/*
 * TWO ARENAS, NOT ONE, and they are not interchangeable.
 *
 * The outgoing one is UNCACHED and the incoming one is CACHED, which was
 * measured rather than chosen - see the note above. So they cannot be one
 * region divided in two, and their depths are separate numbers reported
 * separately.
 *
 * Each is two ceiling-sized slots, which is what the pair of buffers it
 * replaces cost, so the whole change is depth for free: 256 KB in total,
 * exactly as before, dividing into more slots at every length below the
 * ceiling.
 */
uint8_t tx_arena[TX_ARENA_BYTES] __nocache __aligned(XCHG_LINE);
uint8_t rx_arena[RX_ARENA_BYTES] __aligned(XCHG_LINE);

uint8_t *tx_slot_at[X8H7X_RX_DEPTH_MAX];

/* Where each slot starts, and how the arena was divided to get there. The
 * length it was divided FOR is kept so a change can be noticed: the length in
 * force is the state machine's, and these are the transport's view of it. */
uint8_t *rx_slot_at[X8H7X_RX_DEPTH_MAX];
uint32_t rx_stride;
/* The byte count the arena is currently divided for. 32 bits, because the
 * ceiling is 65536 bytes and a 16-bit field holds one less than that. */
uint32_t rx_carved_for;
uint8_t rx_slots;

/*
 * HOW THE RE-DIVISION IS GOING, AND BOTH NUMBERS ARE NEEDED.
 *
 * `recarve_n` counts divisions actually applied. `recarve_deferred_n` counts
 * the times one was wanted and a ring was not idle, so it was left for the
 * next arming.
 *
 * A zero in the first alone cannot say whether the mechanism never had to run
 * or never managed to: that is the false clean this tree keeps paying for, and
 * the slave-select counter was the last one. With both published, `recarve_n`
 * climbing is the depth being gained, and `recarve_deferred_n` climbing while
 * `recarve_n` stays put is a ring that is never idle at an arming - which is
 * the exact failure that had this mechanism removed on 2026-12-02.
 */
uint32_t recarve_n;
uint32_t recarve_deferred_n;

/*
 * How many slots a given length would leave room for, with no side effects.
 *
 * SEPARATE FROM APPLYING IT, because the ring refuses a depth change while
 * any slot is outstanding and the pointers must not move unless it accepted.
 * Planning first means the refusal is seen before anything has been altered.
 *
 * Returns 0 if the arena cannot serve that length at the minimum depth, which
 * is the only reason a commanded length inside the protocol's own bounds can
 * be refused by this end.
 */
/* Divide both arenas. The caller has already had the depth accepted by both
 * rings, which is what guarantees no slot is outstanding while the addresses
 * underneath them change. */
void rx_carve_apply(uint32_t len_bytes, uint8_t depth, uint32_t stride)
{
	uint8_t i;

	for (i = 0u; i < depth; i++) {
		rx_slot_at[i] = &rx_arena[(uint32_t)i * stride];
		tx_slot_at[i] = &tx_arena[(uint32_t)i * stride];
	}
	rx_stride = stride;
	rx_slots = depth;
	rx_carved_for = len_bytes;

	/*
	 * THE OUTGOING SLOT NOW ARMED DECLARES NOTHING. Its address survived
	 * the division - slot 0 is the base of the arena at every depth - but
	 * the superframe that had been armed may have been built into a slot
	 * that has moved, so what is at slot 0 is no longer a superframe
	 * anybody wrote. Four bytes of header saying zero payload makes the
	 * next exchange go out empty instead of clocking a stale length over
	 * stale bytes. See the matching note in `x8h7x_tx_depth`.
	 */
	x8h7_write_header(tx_slot_at[0], 0u);
}

struct x8h7x xchg;
struct x8h7_stats bus_stats;
uint32_t arm_failures;

/*
 * RE-DIVIDE BOTH ARENAS FOR THE LENGTH IN FORCE, WHEN BOTH RINGS ARE IDLE.
 *
 * Both rings are ASKED, and each refuses while anything is outstanding; that
 * refusal is the whole safety argument. A refusal is counted and retried at
 * the next arming, never waited for.
 *
 * THE DEPTHS MOVE TOGETHER OR NOT AT ALL: if the receive ring accepts and the
 * transmit ring refuses, the receive depth is put back before returning.
 *
 * Only rises are taken here. From a completion the ring always holds the slot
 * just filled, so a fall is taken by `recarve_fall` on the thread, right after
 * its own release, when the ring is empty.
 *
 * See docs/notes/m7/x8h7_slave.md, "Re-dividing the arenas".
 */
void recarve_for_length(int take_falls)
{
	uint32_t want = (uint32_t)x8h7x_exchange_words(&xchg)
			* X8H7_WORD_BYTES;
	uint32_t stride = 0;
	uint8_t depth;
	uint8_t was;

	if (want == 0u || want == rx_carved_for) {
		return;
	}

	/*
	 * A FALL IS NOT ATTEMPTED FROM THE COMPLETION HANDLER, because it
	 * cannot succeed there - the ring always holds the slot just filled,
	 * so `rx_in_use` is never zero. Measured before this guard: 22193
	 * deferrals in one ladder, each a carve plan and two refused calls
	 * inside the interrupt that re-arms the link.
	 *
	 * It also makes `recarve_deferred` mean what its declaration says - a
	 * ring refusing a division it could have taken - rather than counting
	 * the handler asking for one it never could.
	 */
	if (take_falls == 0 && want < rx_carved_for) {
		return;
	}

	depth = rx_carve_plan(want, &stride);
	if (depth == 0u) {
		/* The arena cannot serve this length. The park below is what
		 * keeps that from being armed; nothing to do here. */
		return;
	}

	/* The same division under a different length: no address moves, so
	 * record the length and stop retrying every arming. */
	if (depth == rx_slots && stride == rx_stride) {
		rx_carved_for = want;
		return;
	}

	was = xchg.rx_depth;
	if (x8h7x_rx_depth(&xchg, depth) == 0) {
		recarve_deferred_n++;
		return;
	}
	if (x8h7x_tx_depth(&xchg, depth) == 0) {
		(void)x8h7x_rx_depth(&xchg, was);
		recarve_deferred_n++;
		return;
	}

	/* Addresses last, so no ring is ever pointing at a slot that has not
	 * been placed. This also zeroes slot 0's outgoing header, because the
	 * superframe that was armed may have been built into a slot that has
	 * moved - see the note at the end of rx_carve_apply. */
	rx_carve_apply(want, depth, stride);
	recarve_n++;
}

/*
 * The completion-driven cycle's own counters.
 *
 * `eot_n` is exchanges the peripheral reported finished, the number that says
 * this transport is running at all. `nss_edges_n` is chip-select releases
 * seen. `spi_spurious_n` is this peripheral's interrupt firing for something
 * other than completion.
 *
 * `nss_edges_n` IS NOT COUNTED BY DEFAULT. The controller releases chip-select
 * once per 32-bit WORD, not once per exchange, so it never moves with `eot_n`
 * and their difference means nothing. See X8H7_NSS_COUNT.
 *
 * See docs/notes/m7/x8h7_slave.md, "The completion-cycle counters".
 */
static uint32_t eot_n;
uint32_t nss_edges_n;
uint32_t spi_spurious_n;

/*
 * THE FOUR FAULTS SPI_SPURIOUS_N USED TO LUMP TOGETHER, counted apart and
 * published. Four numbers, four different repairs:
 *
 *   ovr   the receive engine did not take a word before the next arrived
 *   udr   the transmit engine did not supply a word in time
 *   fre   the frame the controller clocked did not match what was expected
 *   modf  the chip-select line moved when this side did not expect it
 *
 * See docs/notes/m7/x8h7_slave.md, "The four peripheral faults".
 */
uint32_t spi_ovr_n;
uint32_t spi_udr_n;
uint32_t spi_fre_n;
uint32_t spi_modf_n;

/*
 * AN OVERRUN SINCE THE LAST ARMING, AND HOW MANY TIMES THE PERIPHERAL WAS
 * RESET FOR ONE.
 *
 * After an overrun the peripheral can hold its receive engine request asserted
 * with nothing to read, and clearing `SPE` or `RXDMAEN` does not release it.
 * Only a reset of the block through the clock controller does.
 *
 * Set by the error branch of the interrupt handler, read and cleared by
 * `arm_exchange`, which runs with interrupts off.
 *
 * See docs/notes/m7/x8h7_slave.md, "Overrun and the held receive request".
 */
static bool spi_ovr_since_arm;
uint32_t spi_resets_n;

/*
 * THE LAST SHORT EXCHANGE, BY HOW MUCH, so a short exchange is a diagnosis
 * rather than a verdict.
 *
 * `short_exchanges` says one happened. These say what the peripheral was
 * armed for and what it actually moved, in FRAMES, which at a 32-bit width
 * are words. A `moved` that equals the fallback's armed count whatever length
 * is in force would say the transfer size never followed the negotiation; a
 * `moved` that stops partway through the new length says the engine ran out.
 * The two want opposite repairs, and the counts are the only thing that tells
 * them apart.
 */
uint16_t short_armed_words;
uint16_t short_moved_words;

/*
 * THE FIRST SHORT EXCHANGE SINCE BOOT, LATCHED, and it is the reading that
 * matters rather than the last one.
 *
 * A length above the fallback fails, both ends retreat, and the recovery
 * itself produces further short exchanges - so the LAST short exchange
 * describes the thrash and not the failure. The first one is from the
 * exchange that actually broke, and nothing afterwards can overwrite it.
 *
 * What it decides: an `armed` of 63 words says the peripheral was still armed
 * at the FALLBACK while a longer length was in force, so the transfer size
 * never followed the negotiation. An `armed` of the new length with `moved`
 * near it says the arming was right and the transmit engine ran out at the
 * tail. Those want opposite repairs and no other counter separates them.
 */
uint16_t first_short_armed_words;
uint16_t first_short_moved_words;
uint16_t first_short_in_force_words;
uint8_t first_short_seen;

/*
 * THE FIRST FOUR BYTES OF A HEADER THAT WOULD NOT PARSE, first and last.
 *
 * The header is `size` as a 16-bit value then its check, the size
 * exclusive-ored with 0x5555, so the first two bytes against the second two
 * tell a corrupt size from a corrupt check. The first failure after a length
 * change explains the change; the last is whatever the link settled into.
 *
 * See docs/notes/m7/x8h7_slave.md, "Bytes of a header that would not parse".
 */
uint8_t bad_hdr_first[4];
uint8_t bad_hdr_last[4];
uint16_t bad_hdr_first_words;
uint16_t bad_hdr_last_words;
uint32_t bad_hdr_n;

/*
 * Exchanges the stall path found paused rather than stopped and LEFT ALONE.
 *
 * Published because the repair is invisible otherwise: this climbing while
 * `short_exchanges` stays put is the mid-exchange refill pause being waited
 * out instead of being turned into an underrun. See the chip-select test in
 * the stall classifier.
 */
uint32_t stall_paused_n;

/*
 * ==========================================================================
 * THE WEDGE COUNTERS, which exist because the link had one and could not say so.
 * ==========================================================================
 *
 * `stall_frozen_passes` counts CONSECUTIVE stall polls in which the
 * peripheral's outstanding-frame count has not moved since the previous poll
 * while standing below the armed count. Together with the chip-select level,
 * which says whether cutting the exchange would cut a live one, it is the
 * whole discriminator: see the stall classifier.
 *
 * It is reset by PROGRESS rather than by time, which is what keeps a slow rung
 * from being read as a wedge: at 8 MHz an exchange is slow, but its
 * outstanding count still falls from one poll to the next.
 */
uint32_t stall_frozen_passes;
uint16_t stall_last_remaining;
/* The armed count the previous poll saw, so a re-arming between two polls is
 * visible here instead of needing a store on the arming path. */
uint16_t stall_last_armed;
uint8_t stall_last_valid;

/*
 * CONSECUTIVE DECLARED STOPS SINCE THE LAST VALID EXCHANGE.
 *
 * Counted in declared stops, NOT in polls: a stop needs the outstanding count
 * BELOW the armed count and frozen across polls, which an idle link never
 * shows. Only STALL_STOPPED counts, never STALL_UNARMED, because an arming
 * that did not finish says nothing about the length.
 *
 * See docs/notes/m7/x8h7_slave.md, "Counting declared stops".
 */
uint32_t stall_stops;

/* Whether the length has already been judged for THIS run of frozen polls.
 * The poll count keeps climbing past the limit, and a verdict on every poll
 * past it would spend the settling window exactly as the withdrawn attempt
 * did. Cleared with the poll count, by a valid exchange. */
uint8_t stall_gave_up;

/* Lifetime totals, for the report. `stall_frozen_n` is how often a frozen
 * count was confirmed across polls; `stall_stranded_n` how many of those cut
 * a transfer the controller still held, which is the only case that can cost
 * an exchange; `stall_giveups_n` how often this went on long enough to
 * abandon the length. */
uint32_t stall_frozen_n;
uint32_t stall_stranded_n;
uint32_t stall_giveups_n;
/* Times the wedge limit was reached. With X8H7_WEDGE_RESTART at 0 this is
 * the whole effect: the condition is counted and the part keeps running, so
 * the number can be read on a link that is still up to answer it. */
uint32_t stall_wedges_n;

/*
 * Builds asked for with no length in force yet. Published because the guard
 * that counts it is load-bearing at every startup and silent otherwise: ONE
 * is the ordinary startup call, and anything more says a build ran against an
 * uninitialized transport somewhere this does not expect. See the guard in
 * `build_into`.
 */
uint32_t build_unsized_n;

/*
 * Exchanges whose check field disagreed. THE QUALITY MEASUREMENT: a
 * throughput figure with no error count beside it says nothing about a link
 * running faster than its vendor configured it, which is what the clock
 * change this counter precedes is for.
 */
uint32_t check_errors_n;
uint32_t check_dropped_n;

/*
 * Raised by the interrupt when an exchange finished; consumed by the thread.
 *
 * IT IS NOT THE RECORD OF WHAT IS WAITING, and it never could be: its limit
 * is one, so a second completion before the thread runs is absorbed. That is
 * what made the old one-deep handoff lose exchanges silently. The ring is the
 * record now, and this is only a doorbell - the thread drains the ring and
 * waits here only when the ring is empty, so an absorbed give costs nothing.
 */
K_SEM_DEFINE(exchange_done, 0, 1);

/*
 * PER SLOT, because the slot is what the thread is handed. `rx_len_of` is how
 * many bytes that slot was armed for, read from the peripheral's own
 * transfer-size register; `rx_bad_of` is whether its check field disagreed.
 *
 * THE LENGTH IN FORCE IS NOT THIS LENGTH once a size change is staged, so the
 * thread must bound a buffer by these, never by `x8h7x_exchange_words`.
 *
 * Written in the interrupt, read on the thread with interrupts locked; the
 * thread cannot preempt the completion interrupt, so no barrier is needed.
 *
 * See docs/notes/m7/x8h7_slave.md, "Per-slot length and check".
 */
volatile uint16_t rx_len_of[X8H7X_RX_DEPTH_MAX];
volatile uint8_t rx_bad_of[X8H7X_RX_DEPTH_MAX];
/* The format the slot was clocked in, which says what unit `rx_len_of`
 * holds and how the thread must judge the bytes. */
volatile uint8_t rx_fmt_of[X8H7X_RX_DEPTH_MAX];

/*
 * THE ENGINE IS IDLE BECAUSE THERE IS NOWHERE TO PUT AN EXCHANGE, and how
 * often that has happened.
 *
 * This is the receive side of what the controller's `flow_pause` counts, and
 * it is a measurement of the mechanism working rather than of anything going
 * wrong: the consumer fell behind, so this side stopped being ready, so the
 * controller stopped transferring. Nothing was lost in the process, which is
 * the whole difference between back pressure and a drop.
 *
 * READ IT AGAINST `rx_high`. A `rx_parked` that stays at zero while
 * `rx_high` sits below the depth says the depth was never needed; one that
 * climbs says the consumer is the limit and the link is being paced by it.
 */
uint8_t rx_parked;
uint32_t rx_parks_n;

/*
 * Passes on which the producer had nothing to build into, because every
 * outgoing slot was already built and waiting for the wire.
 *
 * THE TRANSMIT TWIN OF `rx_parked`, and it means the same thing from the
 * other direction: this side is ready to send faster than the link will carry
 * it. Nothing is lost - the payload stays queued in the layers above and goes
 * out a pass later - so a climbing figure here is the producer being paced by
 * the wire, which is what a saturated return direction looks like.
 *
 * READ IT AGAINST `tx_high`. A `tx_blocked` that climbs while `tx_high` sits
 * below the depth would be a contradiction worth investigating; the two
 * should reach their limits together.
 */
uint32_t tx_blocked_n;

/*
 * Completions the ring had no slot for, which is a state nothing either end
 * can now produce.
 *
 * IT IS A TRAP, NOT A STATISTIC. The engine is never armed with no free slot,
 * so bytes cannot arrive with nowhere to go; this counts the return that says
 * they did anyway, which would mean the peripheral completed a transfer this
 * side never armed. It is to read ZERO FOREVER - not small, not small at fast
 * clocks - and the moment it is not, the design is wrong rather than the link
 * being busy.
 */
uint32_t rx_dropped_n;

/*
 * Received headers declaring more than the exchange actually carried.
 *
 * THE MISMATCH COUNTER. With the check field off this is the only sign that
 * the two ends disagree about the length, so it is the one to read when a
 * link is up and delivering nothing usable.
 */
uint32_t rx_oversize_n;

/*
 * How much of this core's time the link costs: cycles inside the completion
 * interrupt, and cycles the thread spends servicing a completed exchange.
 * Measured here rather than with Zephyr's thread statistics so the cost is
 * attributed to the link whatever else runs, and needs no build option.
 *
 * 64-BIT ACCUMULATORS FED BY 32-BIT DIFFERENCES: `k_cycle_get_32` wraps about
 * every nine seconds, so only the per-section difference is 32-bit.
 *
 * See docs/notes/m7/x8h7_slave.md, "Interrupt and thread load".
 */
static uint64_t isr_cycles;
uint64_t thread_cycles;

/*
 * Loop iterations, and the cycles spent in the two places the thread's work
 * actually happens. `thread_cycles / exchanges` is NOT the cost of one
 * exchange: it tracks the exchange period whenever the thread runs more or
 * less than one iteration per exchange. Iterations against exchanges, and the
 * two brackets, attribute the cost instead.
 *
 * See docs/notes/m7/x8h7_slave.md, "What the thread figure cannot say".
 */
uint32_t thread_iters;
uint64_t consume_cycles;
uint64_t build_cycles;

/*
 * Reported in microseconds rather than cycles, because the reply is text and
 * a cycle count at this core's rate overflows a 32-bit field in nine seconds.
 * The conversion is Zephyr's, not an assumed clock rate.
 *
 * READ WITH INTERRUPTS OFF: `isr_cycles` is written at interrupt priority and
 * a 64-bit read on this core is two instructions, so a sample taken across
 * the completion handler could mix halves from before and after it.
 */
void x8h7_load_us(uint32_t *isr_us, uint32_t *thread_us)
{
	unsigned int key = irq_lock();
	uint64_t i = isr_cycles;
	uint64_t t = thread_cycles;

	irq_unlock(key);

	if (isr_us != NULL) {
		*isr_us = (uint32_t)k_cyc_to_us_floor64(i);
	}
	if (thread_us != NULL) {
		*thread_us = (uint32_t)k_cyc_to_us_floor64(t);
	}
}

/*
 * NO INTERRUPT LOCK HERE, unlike the function above, and the difference is
 * the point rather than an oversight. All three of these are written only by
 * the exchange thread, and the verb that reads them is dispatched from
 * `x8h7_consume_incoming` - which runs in that same thread. Writer and
 * reader are one context, so a 64-bit read cannot catch a half-written
 * value. Locking anyway would state a race that does not exist.
 */
void x8h7_work_us(uint32_t *iters, uint32_t *consume_us, uint32_t *build_us)
{
	if (iters != NULL) {
		*iters = thread_iters;
	}
	if (consume_us != NULL) {
		*consume_us = (uint32_t)k_cyc_to_us_floor64(consume_cycles);
	}
	if (build_us != NULL) {
		*build_us = (uint32_t)k_cyc_to_us_floor64(build_cycles);
	}
}

/*
 * How many payload bytes each buffer set is carrying, and therefore whether
 * anything is still waiting for a clock.
 *
 * WHY THIS IS NOT A QUESTION FOR THE PROTOCOL LAYER. Building empties its
 * queues, so asking them afterwards always answers "nothing pending" while a
 * reply sits in a buffer. And a reply reaches the buffer AFTER the arming for
 * the next exchange has already happened, so it leaves one exchange later
 * than the one that asked for it - the request line has to stay asserted
 * across that gap, or the reply waits for traffic that may never come and its
 * reader times out.
 *
 * Measured 2026-11-29: asserting on what was just built got the identity
 * reply out two attempts in three. Asserting on what is actually armed is
 * what closes the third.
 */
volatile uint16_t tx_payload[X8H7X_RX_DEPTH_MAX];

#if X8H7_DWT_LSU
/*
 * Armings measured, their cost in core cycles, and how much of it was spent
 * stalled on memory. Read together through `x8h7_dwt_arming`, and read as
 * DELTAS across one length's traffic rather than as lifetime totals - the
 * tool brackets a point with two reads for exactly that reason.
 */
uint32_t dwt_arm_n;
uint32_t dwt_arm_cyc_tot;
uint32_t dwt_arm_cyc_max;
uint32_t dwt_lsu_tot;
uint32_t dwt_lsu_max;
uint32_t dwt_lsu_sat;

/*
 * Enable the trace block and the two counters this uses.
 *
 * NOT Zephyr's `z_arm_dwt_init`, deliberately: that lives in
 * `arch/arm/include/cortex_m/dwt.h`, which is an internal architecture header
 * and not an interface an application may include. The registers are standard
 * Armv7-M and the vendor's own CMSIS header already declares them, so this
 * uses that and duplicates nothing of the kernel's.
 *
 * `CONFIG_CORTEX_M_DWT` is already y in this build, which compiles that
 * header's users in; it does not by itself set the enable bit, because
 * nothing in this image asks the kernel for timing functions.
 */
void dwt_lsu_init(void)
{
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->LSUCNT = 0u;
	DWT->CYCCNT = 0u;
	/*
	 * The cycle counter for the duration and the load-store event enable
	 * for the stall count. The other profiling counters are left alone:
	 * each costs nothing to leave off and this measures one thing.
	 */
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk | DWT_CTRL_LSUEVTENA_Msk;
}
#endif

/* ----------------------------------------------------------------- DMA */

struct dma_block_config tx_block;
struct dma_block_config rx_block;
struct dma_config tx_cfg;
struct dma_config rx_cfg;

/*
 * Arm one exchange: abort whatever the peripheral was doing, start both
 * engines, declare the length, then enable the peripheral and let the engines
 * fill the queue before any clock arrives.
 *
 * CALLED FROM THE INTERRUPT. Only register writes and `dma_reload`;
 * `dma_config` runs once at init.
 *
 * THE ORDER IS THE WHOLE POINT, AND IT IS THE VENDOR'S ORDER, from
 * `HAL_SPI_TransmitReceive_DMA`: receive engine, transmit engine, transfer
 * size, then the peripheral enabled LAST. Enabling it releases the first
 * transmit request before the controller's first edge, so the queue is full
 * with nothing written by hand. `CSTART` is a controller-only bit and is not
 * set here at all.
 *
 * See docs/notes/m7/x8h7_slave.md, "Arming order".
 */
/*
 * THE WIRE FORMAT THE PERIPHERAL IS PROGRAMMED FOR. `program_peripheral`
 * programs format P and sets this; the arming reprograms only when the
 * state machine asks for the other, so a compare is the whole cost of an
 * exchange that does not switch.
 *
 * FORMAT S IS 8-BIT FRAMES PACKED FOUR TO A WORD. The memory-access engines
 * stay at four-byte elements: at an 8-bit data size and a four-frame queue
 * threshold, each 32-bit access moves four frames, the first on the wire in
 * the lowest byte - wire order in memory, as the stock driver's buffer has
 * it. The check unit is off, so all 256 bytes come from the buffer. All
 * three fields change only with the peripheral disabled, as the arming
 * leaves it. See docs/STOCK_STARTUP.md.
 */
uint8_t periph_format = X8H7X_FORMAT_P;
uint32_t format_programmed_n;

static void apply_format(SPI_TypeDef *spi, uint8_t format)
{
	if (format == X8H7X_FORMAT_S) {
		LL_SPI_DisableCRC(spi);
		LL_SPI_SetDataWidth(spi, LL_SPI_DATAWIDTH_8BIT);
		LL_SPI_SetFIFOThreshold(spi, LL_SPI_FIFO_TH_04DATA);
	} else {
		LL_SPI_SetDataWidth(spi, LL_SPI_DATAWIDTH_32BIT);
		LL_SPI_SetFIFOThreshold(spi, LL_SPI_FIFO_TH_01DATA);
#if X8H7_CHECK_FIELD != X8H7_CHECK_FIELD_NONE
		LL_SPI_EnableCRC(spi);
#endif
	}
	periph_format = format;
	format_programmed_n++;
}

static void arm_exchange(const struct x8h7x_arm *a)
{
	SPI_TypeDef *spi = SPI_REG;
	const uint8_t *src = tx_slot_at[a->tx_buf] + a->offset;
	int rc;
	/*
	 * THE INSTRUMENT MUST BE DECIDED, NOT ASSUMED ABSENT. `#if` on an
	 * undefined identifier is 0 in C, silently, so both brackets would
	 * compile out and the counters would read zero. The condition is
	 * asserted rather than trusted.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The instrument must be defined".
	 */
#if !defined(X8H7_DWT_LSU)
#error "X8H7_DWT_LSU must be defined above arm_exchange, or its brackets \
compile out silently and the stall counters read zero forever."
#endif
#if X8H7_DWT_LSU
	/*
	 * TWO DEBUG-BLOCK ACCESSES AND NOTHING CACHED. The accumulate happens
	 * at the bottom, after the peripheral is enabled and the fence has
	 * run, so no store of this instrument's lands inside the window that
	 * must not be widened. See X8H7_DWT_LSU.
	 */
	const uint32_t dwt_t0 = DWT->CYCCNT;

	DWT->LSUCNT = 0u;
#endif

	/*
	 * ABORT. Not just clearing the enable bit: like the silicon vendor's
	 * `SPI_AbortTransfer`, clear the enable bit, GATE BOTH ENGINE REQUESTS
	 * and clear every status flag.
	 *
	 * ONE ACCESS PER REGISTER, NOT ONE PER BIT. IFCR is write-to-clear, so
	 * one plain WRITE of all the masks is exact, and order among them does
	 * not matter. IER and CFG1 hold live state this path does not own, so
	 * each keeps one read-modify-write.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Aborting the peripheral".
	 */
	/*
	 * READ BEFORE THE ABORT, which clears the flag. An overrun that
	 * arrived with the completion is still only in `SR`; one the error
	 * branch of the handler already cleared is in `spi_ovr_since_arm`.
	 */
	const bool overran = spi_ovr_since_arm ||
			     (READ_BIT(spi->SR, SPI_SR_OVR) != 0u);

	LL_SPI_Disable(spi);
	CLEAR_BIT(spi->CFG1, SPI_CFG1_TXDMAEN | SPI_CFG1_RXDMAEN);
	CLEAR_BIT(spi->IER, SPI_IER_EOTIE | SPI_IER_OVRIE | SPI_IER_UDRIE);
	WRITE_REG(spi->IFCR,
	          SPI_IFCR_EOTC | SPI_IFCR_TXTFC | SPI_IFCR_OVRC |
	          SPI_IFCR_UDRC | SPI_IFCR_TIFREC | SPI_IFCR_MODFC |
	          SPI_IFCR_SUSPC);

	/*
	 * AFTER AN OVERRUN, RESET THE PERIPHERAL BEFORE ARMING IT. The abort
	 * above does not release a receive request held after an overrun; only
	 * a reset of the block does. See `spi_ovr_since_arm`.
	 *
	 * The reset returns every register of the block to its reset value, so
	 * `program_peripheral` writes back what `configure_peripheral` set;
	 * the enables and transfer size are written below on every arming
	 * anyway. Clocks and pins live outside the block and are untouched. It
	 * widens this arming, accepted because the exchange that overran is
	 * already lost.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Reset after an overrun".
	 */
	if (overran) {
		LL_APB1_GRP1_ForceReset(LL_APB1_GRP1_PERIPH_SPI3);
		LL_APB1_GRP1_ReleaseReset(LL_APB1_GRP1_PERIPH_SPI3);
		program_peripheral(spi);
		spi_resets_n++;
	}
	spi_ovr_since_arm = false;

	/* After the reset above, which leaves format P programmed. */
	if (a->format != periph_format) {
		apply_format(spi, a->format);
	}

	/*
	 * ------------------------------------------------------------------
	 * ARM. Each engine started, then ITS OWN request enabled.
	 * ------------------------------------------------------------------
	 *
	 * The order is the vendor's: start the engine, then open the request
	 * line to it. Opening the request before the engine is running is what
	 * lets the peripheral ask for a byte that nothing is listening for.
	 */

	/*
	 * THE TWO UNITS, CONVERTED ONCE AND NAMED. `dma_reload`'s size is in
	 * BYTES; the peripheral's transfer-size register counts data frames,
	 * which are words in format P and bytes in format S.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The engines count bytes".
	 */
	const uint32_t len_bytes = (uint32_t)a->len_frames *
				   x8h7x_frame_bytes(a->format);

	/*
	 * A ZERO LENGTH IS REFUSED RATHER THAN ARMED, and this check is what
	 * licenses dropping the two `dma_start` calls below.
	 *
	 * `len_frames` is at least the 63 words of the format P fallback or
	 * the 256 bytes of format S, so it cannot be zero by any
	 * route this code has - but "cannot happen" is the reasoning that put
	 * the ambiguity in the short-exchange counters. With it checked, a
	 * reloaded engine is always left running, which is the premise the
	 * removal rests on.
	 */
	if (len_bytes == 0u) {
		arm_failures++;
		return;
	}

	/*
	 * NO `dma_start` AFTER A `dma_reload`: IT WAS A VERIFIED NO-OP.
	 *
	 * Read out of Zephyr's own driver rather than assumed.
	 * `dma_stm32_reload` ends with `stream->busy = true;
	 * stm32_dma_enable_stream(dma, id);` - so the stream is RUNNING when
	 * it returns. `dma_stm32_start` then opens with "Repeated start :
	 * return now if channel is already started" and returns 0 without
	 * touching the peripheral. Its only other failure is an identifier
	 * past `max_streams`, which `dma_reload` rejected first against the
	 * same bound, so the error branch that followed could not fire.
	 *
	 * What it cost: two indirect calls through the driver's interface
	 * table plus two reads of the stream's control register per exchange,
	 * for no effect, on the path measured at 1392 core cycles.
	 *
	 * Receive is still reloaded first, because it has nowhere to put a
	 * byte until armed and the first byte arrives on the same edge as the
	 * first one sent.
	 */
	rc = dma_reload(dma_rx_dev, DMA_RX_CHANNEL,
			(uint32_t)LL_SPI_DMA_GetRxRegAddr(spi),
			(uint32_t)(rx_slot_at[a->rx_buf] + a->offset),
			len_bytes);
	if (rc < 0) {
		arm_failures++;
		return;
	}
	LL_SPI_EnableDMAReq_RX(spi);

	/* Transmit gets the WHOLE buffer: no byte is written by hand, so there
	 * is no length to adjust and nothing to account for against the
	 * transfer size. */
	rc = dma_reload(dma_tx_dev, DMA_TX_CHANNEL,
			(uint32_t)src,
			(uint32_t)LL_SPI_DMA_GetTxRegAddr(spi), len_bytes);
	if (rc < 0) {
		arm_failures++;
		return;
	}
	LL_SPI_EnableDMAReq_TX(spi);

	/* DATA FRAMES HERE, because this register counts them. The engines
	 * above were given the same number in bytes. */
	LL_SPI_SetTransferSize(spi, a->len_frames);

	/*
	 * NOTHING OF THE STALL PATH'S IS TOUCHED HERE, AND THAT IS DELIBERATE.
	 * Any store between the transfer size and the enable widens the window
	 * this function says must not be widened, and has measurably cost
	 * checks. A new arming reloads the outstanding count, so
	 * `stall_reason` clears its own counters on the thread, and
	 * `stall_last_armed` covers the rest.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "No stall stores in the arming".
	 */

	/*
	 * The completion interrupt, re-enabled per exchange because the abort
	 * above disabled it. This is what drives the cycle; without it the
	 * peripheral finishes an exchange and nothing ever hears about it.
	 *
	 * The error interrupts come with it so an overrun or underrun arrives
	 * as a count rather than as a link that has quietly stopped.
	 */
	/* One read-modify-write rather than three, for the reason the
	 * teardown above states: IER holds enables this path does not own, so
	 * it keeps the read, but it only needs one. */
	SET_BIT(spi->IER, SPI_IER_EOTIE | SPI_IER_OVRIE | SPI_IER_UDRIE);

	/*
	 * ENABLED LAST. Both engines are running and both request lines are
	 * open, so the transmit request is raised and served the moment the
	 * peripheral comes up - before the controller's next falling edge. The
	 * fence makes that write visible before this handler returns.
	 */
	LL_SPI_Enable(spi);
	barrier_dsync_fence_full();

#if X8H7_DWT_LSU
	/*
	 * ==================================================================
	 * EVERYTHING OF THE INSTRUMENT'S THAT WRITES MEMORY HAPPENS HERE,
	 * below the enable and the fence, where a cache miss costs the
	 * exchange nothing because the peripheral is already live.
	 * ==================================================================
	 *
	 * Putting an accumulate above this point is the fault this instrument
	 * exists to find: 0.1.10 cleared two statics between the transfer size
	 * and the enable and lost 512 bytes between 0.3% and 3.3% of its
	 * checks.
	 */
	{
		const uint32_t cyc = DWT->CYCCNT - dwt_t0;
		const uint32_t lsu = DWT->LSUCNT & 0xFFu;

		dwt_arm_n++;
		dwt_arm_cyc_tot += cyc;
		if (cyc > dwt_arm_cyc_max) {
			dwt_arm_cyc_max = cyc;
		}
		dwt_lsu_tot += lsu;
		if (lsu > dwt_lsu_max) {
			dwt_lsu_max = lsu;
		}
		/* Eight bits: 255 may be 255 or may be any multiple of 256
		 * beyond it, so the total above is a floor whenever this
		 * climbs. Published rather than hidden. */
		if (lsu >= 255u) {
			dwt_lsu_sat++;
		}
	}
#endif
}

/*
 * ARM, OR LEAVE THE ENGINE IDLE BECAUSE THERE IS NOWHERE TO PUT AN EXCHANGE.
 * Every arming goes through here, so the two things that must happen at an
 * arming boundary happen in one place.
 *
 * THE PARK: armed with no slot free, the bytes would have to be thrown away,
 * so nothing is armed and the controller, already held off, waits.
 *
 * THE CARVE: the arena is divided for the length in force before anything is
 * armed at it. Only a fall arrives here unarranged, and a slot larger than the
 * length is safe, so a refused division is retried next arming.
 *
 * CALLED WITH INTERRUPTS OFF, always. Two armings of one peripheral at once
 * tear down a transfer that is still running.
 *
 * See docs/notes/m7/x8h7_slave.md, "Arm or park".
 */
void arm_or_park(struct x8h7x_arm *a)
{
	/*
	 * THE ARENA IS RE-DIVIDED HERE: rises only, never waiting. Both rings
	 * are asked, and a refusal is counted and taken as an answer. A fall
	 * cannot succeed in a completion handler, so it is not asked for here.
	 *
	 * A CARVE MOVES THE RING TO SLOT 0, AND THE ARMING HAS TO FOLLOW. `a`
	 * holds slot indices from before the carve, which can name a slot the
	 * new division does not have, so they are re-read after one.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Re-dividing at an arming".
	 */
	{
		uint32_t carves_before = recarve_n;

		recarve_for_length(0);
		if (recarve_n != carves_before) {
			a->rx_buf = xchg.rx_slot;
			a->tx_buf = xchg.tx_slot;
		}
	}

	/*
	 * ==================================================================
	 * A SLOT TOO SMALL FOR THE LENGTH IN FORCE IS NEVER ARMED.
	 * ==================================================================
	 *
	 * The invariant this transport rests on is that a slot may be LARGER
	 * than the length in force and never smaller. If it is ever smaller,
	 * the receive engine writes past its slot into the next one and the
	 * transmit engine clocks the next slot's bytes out onto the wire -
	 * silently, with the check field at the far end as the only sign.
	 *
	 * The state machine now holds a rise until both rings are idle, which
	 * is exactly when the division can be changed, so this cannot happen.
	 * It is checked anyway because the cost of being wrong is corruption
	 * that looks like a bad cable: parked instead, which stops the link
	 * and says so in `rx_parked` rather than putting stale bytes on the
	 * wire. MEASURED on 2026-12-02: eight exchanges of check field 0000
	 * and both ends at the fallback, from exactly this.
	 */
	/* Words times four, because the arena is measured in bytes. */
	if ((uint32_t)x8h7x_exchange_words(&xchg) * X8H7_WORD_BYTES >
	    rx_carved_for) {
		a->park = 1u;
	}
	/*
	 * NOR A SLOT THE DIVISION DOES NOT HAVE. A slot past the depth keeps
	 * whatever address an earlier division gave it, which can lie so near
	 * the end of the arena that the length in force runs past it. The
	 * carve above now hands the arming slot 0, so this should never
	 * fire; it is here because what it prevents is writes into the kernel.
	 */
	if (a->rx_buf >= rx_slots || a->tx_buf >= rx_slots) {
		a->park = 1u;
	}

	if (a->park) {
		/* Counted on the transition, so the figure is times the
		 * consumer was the limit rather than exchanges that did not
		 * happen - which would be a number with no ceiling. */
		if (!rx_parked) {
			rx_parked = 1u;
			rx_parks_n++;
		}
		/*
		 * AND THE CONTROLLER IS TOLD. A park leaves nothing armed, so
		 * a controller not held off would clock an exchange into a
		 * peripheral with no engine behind it and count a bad
		 * exchange; enough of those drive it to the fallback length.
		 * The controller honors the line without a bound.
		 *
		 * See docs/notes/m7/x8h7_slave.md, "Holding off on a park".
		 */
		if (!flow_held) {
			flow_held = 1u;
			flow_holdoff_n++;
			gpio_pin_set_dt(&flow_line, 1);
		}
		return;
	}

	rx_parked = 0u;
	arm_exchange(a);
}

/* ------------------------------------------------ the exchange boundary */

/*
 * COMPLETION DRIVES THE CYCLE. THE PIN EDGE ONLY REPORTS.
 *
 * The peripheral raises end-of-transfer when it has moved the frames it was
 * armed for, and THAT is what hands the buffer up and arms the next exchange.
 * It cannot fire part way through a transfer.
 *
 * How many bytes moved is read from the peripheral, never assumed from what
 * was armed. A stall is detected by sampling the peripheral's outstanding
 * frame count twice; see THE STALL PATH below.
 *
 * See docs/notes/m7/x8h7_slave.md, "Completion drives the cycle".
 */

/*
 * End of transfer: the peripheral has moved every frame it was armed for.
 *
 * THIS RE-ARMS EVERY EXCHANGE THAT COMPLETES, and for a long time it was the
 * only place that re-armed at all. It runs after the last clock of an
 * exchange, so it cannot tear down a transfer that is still going - which is
 * the whole reason the cycle moved here off the pin edge.
 *
 * ONE OTHER PLACE RE-ARMS NOW: the thread's stall path, for exchanges that
 * stop part way and therefore never reach here. It holds interrupts off while
 * it does, and only after sampling the outstanding-frame count twice to
 * confirm nothing is moving - because the hazard this comment used to rule out
 * by being the sole writer is now ruled out by that confirmation instead. A
 * reader changing either path needs to know about both.
 */
/*
 * WRAPPED RATHER THAN INSTRUMENTED AT EACH RETURN. The handler below leaves
 * by several paths - a spurious interrupt, a short exchange, a completion -
 * and timing it by adding a line to each one is a change that works until
 * someone adds the next return. The wrapper cannot miss a path.
 */
static void x8h7_spi_isr_body(const void *arg);

void x8h7_spi_isr(const void *arg)
{
	uint32_t started = k_cycle_get_32();

	x8h7_spi_isr_body(arg);
	cyc_add(&isr_cycles, started);
}

static void x8h7_spi_isr_body(const void *arg)
{
	SPI_TypeDef *spi = SPI_REG;
	struct x8h7x_arm next;
	uint16_t armed;
	uint16_t remaining;
	uint16_t moved;
	/* TWO INDICES, because the two engines no longer share one. The
	 * outgoing set is what has finished being clocked out; the incoming
	 * set is what has just been filled and is about to be handed up. They
	 * are equal until the first exchange is handed up and then diverge. */
	uint8_t finished_tx;
	uint8_t finished_rx;
	uint8_t finished_fmt;
	uint8_t check_bad = 0u;
	int rc;

	ARG_UNUSED(arg);

	if (!LL_SPI_IsActiveFlag_EOT(spi)) {
		/*
		 * Something else woke this. The error flags are enabled so an
		 * overrun or underrun is visible rather than silent; count it
		 * and clear, because a flag left set would re-enter this
		 * handler forever.
		 */
		spi_spurious_n++;
		/* READ BEFORE CLEARING, and counted one by one. Clearing all
		 * four and incrementing one total is what made this failure
		 * unnameable: the flag that stopped the transfer was gone
		 * before anything recorded which it had been. */
		if (LL_SPI_IsActiveFlag_OVR(spi)) {
			spi_ovr_n++;
			spi_ovr_since_arm = true;
		}
		if (LL_SPI_IsActiveFlag_UDR(spi)) {
			spi_udr_n++;
		}
		if (LL_SPI_IsActiveFlag_FRE(spi)) {
			spi_fre_n++;
		}
		if (LL_SPI_IsActiveFlag_MODF(spi)) {
			spi_modf_n++;
		}
		LL_SPI_ClearFlag_OVR(spi);
		LL_SPI_ClearFlag_UDR(spi);
		LL_SPI_ClearFlag_FRE(spi);
		LL_SPI_ClearFlag_MODF(spi);
		return;
	}

	LL_SPI_ClearFlag_EOT(spi);
	LL_SPI_ClearFlag_TXTF(spi);
	eot_n++;

/*
 * ANY CHECK FIELD, for the same reason as the setup in `configure_peripheral`:
 * a test for one width compiles the counting out for the others, and
 * `check_errors` then reads zero for ever.
 *
 * See docs/notes/m7/x8h7_slave.md, "Counting check errors for any field".
 */
#if X8H7_CHECK_FIELD != X8H7_CHECK_FIELD_NONE
	/*
	 * THE CHECK FIELD DISAGREED, so what arrived is not what was sent.
	 *
	 * Read before anything else is decided about this exchange, because
	 * the flag belongs to the transfer that just ended and the next one
	 * can start during this handler.
	 *
	 * The payload is NOT parsed. Its header would very likely still check
	 * out - four bytes guarded by one exclusive-or of the length - so
	 * passing it on would deliver corrupted subframes to peripherals that
	 * have nothing of their own over them.
	 *
	 * NOT A STALL. The exchange is counted and the cycle continues; the
	 * controller reissues a request whose answer it did not get, and the
	 * next exchange carries it. Stopping here would turn one corrupted
	 * transfer into a dead link.
	 */
	check_bad = LL_SPI_IsActiveFlag_CRCERR(spi) ? 1u : 0u;
	if (check_bad) {
		LL_SPI_ClearFlag_CRCERR(spi);
		check_errors_n++;
	}
#endif

	/* Read what moved rather than assuming the full length: the count is
	 * what told us, on hardware, that a previous design reported a clean
	 * exchange of data it had never received. */
	armed = (uint16_t)LL_SPI_GetTransferSize(spi);
	remaining = (uint16_t)LL_SPI_GetRemainingDataFrames(spi);
	moved = (remaining > armed) ? 0u : (uint16_t)(armed - remaining);

	/* All three read BEFORE the call below, which is what advances them:
	 * the arming it does may bring a staged format into force. */
	finished_tx = xchg.tx_slot;
	finished_rx = xchg.rx_slot;
	finished_fmt = x8h7x_format(&xchg);

	rc = x8h7x_exchange_done(&xchg, moved, &next);

	if (rc == X8H7X_SHORT) {
		/* KEPT BEFORE THE RE-ARM, which overwrites the registers these
		 * came out of. Published so a short exchange says by how much:
		 * see short_armed_words. */
		short_armed_words = armed;
		short_moved_words = moved;
		if (!first_short_seen) {
			first_short_seen = 1u;
			first_short_armed_words = armed;
			first_short_moved_words = moved;
			/* The length in force at that moment, so the three
			 * numbers can be compared without assuming which
			 * length the arming was using. */
			first_short_in_force_words =
				x8h7x_exchange_words(&xchg);
		}
		arm_or_park(&next);
		return;
	}

	/*
	 * The exchange happened on the wire, so the outgoing superframe has
	 * been clocked out whatever became of the incoming one. It is no
	 * longer waiting for anything.
	 */
	tx_payload[finished_tx] = 0u;

	/*
	 * AND THE SLOT IT CAME OUT OF NOW DECLARES NOTHING.
	 *
	 * Four bytes, and they are what stops a duplicate. If the producer has
	 * nothing built, the state machine arms this same slot again - so
	 * without this write its subframes would be clocked a second time and
	 * delivered a second time, which on a byte pipe is duplicated bytes in
	 * the stream. With it, the exchange goes out empty and `tx_empty`
	 * counts the wire time rather than a counter calling the duplicate
	 * harmless.
	 *
	 * Written BEFORE the arming below, because the arming may be of this
	 * very slot.
	 */
	x8h7_write_header(tx_slot_at[finished_tx], 0u);

	if (rc == X8H7X_TAKEN) {
		/* The slot the receive engine filled, which is the index read
		 * BEFORE the call above advanced it. The descriptor and the
		 * bytes have to name the same exchange, and reading the index
		 * afterwards would name the one about to arrive. */
		rx_len_of[finished_rx] = armed;
		rx_bad_of[finished_rx] = check_bad;
		rx_fmt_of[finished_rx] = finished_fmt;
	}

	if (rc == X8H7X_NO_SLOT) {
		/* The trap, not a path: see the counter's own declaration. */
		rx_dropped_n++;
	}

	/*
	 * Ask the controller to wait while the ring has no slot spare for the
	 * exchange after the one now armed. Set before the arming below and
	 * before the wake, so the line is already asserted if the controller
	 * starts looking immediately.
	 */
	if (x8h7x_rx_hold(&xchg) && !flow_held) {
		flow_held = 1u;
		flow_holdoff_n++;
		gpio_pin_set_dt(&flow_line, 1);
	}

	/* Arm before waking anyone: the controller may start the next
	 * exchange immediately and does not wait for a thread. */
	arm_or_park(&next);

	/*
	 * NOT WOKEN FOR AN EXCHANGE THAT WAS NOT PUBLISHED. There would be
	 * nothing for the thread to take, and a full ring means it already has
	 * work queued - so a wake here would only have it find nothing and go
	 * back to waiting.
	 */
	if (rc == X8H7X_TAKEN) {
		k_sem_give(&exchange_done);
	}
}

/*
 * THE CONDITION IS ASSERTED, NOT TRUSTED, for the reason recorded against
 * `X8H7_DWT_LSU` above and paid for again on 2026-12-05: `#if` on an
 * undefined identifier is 0 in C, silently, so a bracket whose switch is
 * defined BELOW it compiles out with a clean build and no warning. The off
 * form cannot show that, because the accidental answer and the right one are
 * both 0. This is what makes the on form fail loudly instead.
 */
#if !defined(X8H7_NSS_IRQ)
#error "X8H7_NSS_IRQ must be defined above every bracket that tests it, or \
the slave-select handler silently vanishes from a build that asked for it."
#endif
#if X8H7_NSS_IRQ
struct gpio_callback nss_cb;

void nss_rising(const struct device *port, struct gpio_callback *cb,
		       gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

#if X8H7_ARM_ONCE
	xchg.stats.short_exchanges++;
	return;
#endif

	/*
	 * REPORT ONLY. No abort, no re-arm, nothing written to the peripheral.
	 *
	 * End-of-transfer owns the cycle. This handler exists for the one case
	 * completion cannot see: the controller releasing chip select before
	 * the agreed length, which raises no completion at all.
	 *
	 * It does not try to tell a short exchange from a complete one here.
	 * By the time it runs the next transfer is often already under way, so
	 * the peripheral's counters describe THAT transfer rather than the one
	 * that just ended - which is how reading them here produced a figure
	 * for bytes moved that no engine, buffer or error flag agreed with.
	 * The edge is counted; completion reports the lengths.
	 */
	nss_edges_n++;
}
#endif /* X8H7_NSS_IRQ */

/*
 * THE PERIPHERAL'S OWN REGISTERS, apart from its clocks and pins, so the
 * same writes serve the start and the reset `arm_exchange` makes after an
 * overrun. Everything the block's reset returns to its reset value and the
 * arming path does not write itself is here.
 */
void program_peripheral(SPI_TypeDef *spi)
{
	LL_SPI_Disable(spi);

	LL_SPI_SetMode(spi, LL_SPI_MODE_SLAVE);
	LL_SPI_SetClockPolarity(spi, LL_SPI_POLARITY_LOW);     /* mode 0 */
	LL_SPI_SetClockPhase(spi, LL_SPI_PHASE_1EDGE);
	LL_SPI_SetTransferBitOrder(spi, LL_SPI_MSB_FIRST);
	/*
	 * THE DECLARED FALLBACK FORMAT AND THE REGISTER THIS LINE WRITES HAVE
	 * TO BE THE SAME WIDTH, and until this assertion they only had to look
	 * like it.
	 *
	 * `X8H7_FALLBACK_DATAWIDTH` in shared/x8h7.h says what width the link
	 * recovers at, and `tools/linkpair.py` compares it against the width
	 * parsed out of this call. That makes the checker the only thing
	 * holding the two together - and a checker is not a build. Editing the
	 * declaration alone would leave a firmware that clocks one width while
	 * declaring another, and the cross-tree check would pass because the
	 * driver was told the same wrong thing.
	 *
	 * So the build refuses instead. There is no runtime cost: the width is
	 * a constant and this resolves at compile time.
	 */
	BUILD_ASSERT(X8H7_FALLBACK_DATAWIDTH == 32u,
		     "the declared fallback data width is not the 32 bits "
		     "this peripheral is programmed for");
	LL_SPI_SetDataWidth(spi, LL_SPI_DATAWIDTH_32BIT);
	LL_SPI_SetTransferDirection(spi, LL_SPI_FULL_DUPLEX);

/*
 * ANY CHECK FIELD AT ALL, not only the 16-bit one. The width is chosen inside,
 * from the selected field, so adding a third field cannot silently turn the
 * unit off again.
 *
 * See docs/notes/m7/x8h7_slave.md, "Enabling any check field".
 */
#if X8H7_CHECK_FIELD != X8H7_CHECK_FIELD_NONE
	/*
	 * THE CHECK FIELD, IN THE PERIPHERAL'S OWN REGISTER.
	 *
	 * It costs this core nothing: the shift register computes it as the
	 * bits go past. `X8H7_CHECK_BYTES` of it follow the payload on every
	 * exchange - four at the 32-bit width this builds - and are NOT
	 * counted in the transfer size, so the engines stay programmed for the
	 * payload alone and never see these bytes.
	 *
	 * The count was written here as "two bytes" and stayed that way
	 * through the move to a 32-bit check field, which is the one place a
	 * reader goes to find out how far past the payload the check sits.
	 *
	 * Written while the peripheral is disabled, which is the only time the
	 * enable bit may move, and left alone by `arm_exchange` afterwards.
	 */
	/*
	 * AND THE CHECK FIELD'S WIDTH, for the same reason as the data width
	 * above. `X8H7_FALLBACK_CHECK` says how many bytes ride past the
	 * payload in the state the link recovers at, and this line is what
	 * programs it. A disagreement moves where the payload ends, so every
	 * check fails on correct data - and the cross-tree checker would still
	 * pass, because the driver would have been told the same wrong number.
	 */
	BUILD_ASSERT(X8H7_FALLBACK_CHECK == X8H7_CHECK_BYTES,
		     "the declared fallback check width is not the width "
		     "this peripheral is programmed for");
#if X8H7_CHECK_FIELD == X8H7_CHECK_FIELD_CRC32
	BUILD_ASSERT(X8H7_CHECK_BYTES == 4u,
		     "a 32-bit check field has to be four bytes wide");
	LL_SPI_SetCRCWidth(spi, LL_SPI_CRC_32BIT);
	/*
	 * THE WIDE-COMPUTATION BIT, AND IT IS MANDATORY AT 32 BITS.
	 *
	 * A 32-bit check has a 33-bit polynomial, so the polynomial register
	 * can only hold its low 32 bits and this bit is what tells the
	 * hardware the leading term is there. At 16 bits the same fact was
	 * expressed the other way round - an explicit leading term written
	 * into the register, with this bit left clear at its reset value - so
	 * the two widths need OPPOSITE treatment and X8H7_CHECK_POLY_REG
	 * changed with it.
	 *
	 * Getting this wrong does not fail loudly. It makes the part append a
	 * value no standard check produces, which looks exactly like a
	 * disagreement about parameters; recognizing it the first time took a
	 * sweep of 12544 parameter and span combinations.
	 */
	LL_SPI_EnableFullSizeCRC(spi);
#else
	BUILD_ASSERT(X8H7_CHECK_BYTES == 2u,
		     "a 16-bit check field has to be two bytes wide");
	/* At 16 bits the leading term is written into the register instead,
	 * and the wide-computation bit stays clear at its reset value. The
	 * two widths need opposite treatment, which is why the selection is
	 * made here rather than assumed. */
	LL_SPI_SetCRCWidth(spi, LL_SPI_CRC_16BIT);
#endif
	/* The register form, which differs by width - see
	 * X8H7_CHECK_POLY_REG. Passing the wrong one of the two is what made
	 * the part append a value no standard check could produce.
	 */
	LL_SPI_SetCRCPolynomial(spi, X8H7_CHECK_POLY_REG);
	LL_SPI_SetTxCRCInitPattern(spi, LL_SPI_TXCRCINIT_ALL_ONES_PATTERN);
	LL_SPI_SetRxCRCInitPattern(spi, LL_SPI_RXCRCINIT_ALL_ONES_PATTERN);
	LL_SPI_EnableCRC(spi);
#else
	LL_SPI_DisableCRC(spi);
#endif

	/*
	 * SOFTWARE SLAVE-SELECT, WHICH IS WHAT THE VENDOR'S FIRMWARE USES. The
	 * peripheral shifts on the clock and the exchange is bounded by the
	 * transfer size. With hardware management it waits for its own
	 * slave-select input and, on this board, never shifted at all.
	 *
	 * The edge interrupt is unaffected: the external interrupt controller
	 * watches the pin whichever peripheral owns it.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "Software slave-select".
	 */
	LL_SPI_SetNSSMode(spi, LL_SPI_NSS_SOFT);

	/*
	 * THE ENGINE REQUEST LINES ARE NOT OPENED HERE ANY MORE. They used to
	 * be enabled once, at initialization, and left on for the life of the
	 * firmware. `arm_exchange` now gates them per exchange, the way the
	 * silicon vendor's driver does: closed while the engines are reloaded,
	 * and each one opened immediately after its own engine is started.
	 *
	 * Leaving them open across a reload means the peripheral can raise a
	 * request against an engine that is being reprogrammed underneath it.
	 */

	/* Format P is what was just programmed, so the next arming in format
	 * S reprograms it, including after a reset of the block. The queue
	 * threshold is written for the same reason: a reset leaves it at one
	 * frame, and so does this. */
	LL_SPI_SetFIFOThreshold(spi, LL_SPI_FIFO_TH_01DATA);
	periph_format = X8H7X_FORMAT_P;
}
