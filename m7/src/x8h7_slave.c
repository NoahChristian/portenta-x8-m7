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

#include <zephyr/kernel.h>
#include <zephyr/cache.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/kernel/thread_stack.h>
#include <zephyr/device.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/stm32_clock_control.h>
#include <zephyr/drivers/dma.h>
#include <zephyr/drivers/dma/dma_stm32.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/irq.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/reboot.h>

#include <stm32_ll_bus.h>
#include <stm32_ll_spi.h>

#include "x8h7.h"
#include "x8h7_xchg.h"
#include "bootepoch.h"

/* Provided by main.c, which owns the protocol layers above this one. */
size_t x8h7_build_outgoing(uint8_t *buf, size_t cap);
void x8h7_consume_incoming(const uint8_t *payload, uint16_t size);
int x8h7_bus_pending(void);

#define BUS_NODE  DT_NODELABEL(spi3)
#define USER_NODE DT_PATH(zephyr_user)

#if !DT_NODE_HAS_STATUS(BUS_NODE, okay)
#error "spi3 must be enabled: this transport drives its registers directly."
#endif

#if !DT_NODE_HAS_PROP(BUS_NODE, dmas)
#error "spi3 needs tx and rx dmas: this transport arms them per exchange, which \
is the entire reason it exists."
#endif

/*
 * The slave-select pin, named separately from the peripheral's pin control so
 * that the edge and the mux are obviously two different uses of one pin.
 */
#define NSS_GPIOS_NODE DT_PHANDLE_BY_IDX(USER_NODE, x8h7_nss_gpios, 0)
#if !DT_NODE_HAS_PROP(USER_NODE, x8h7_nss_gpios)
#error "zephyr,user needs x8h7-nss-gpios naming the slave-select pin, so the \
exchange boundary can be taken as an interrupt."
#endif

static const struct gpio_dt_spec nss = GPIO_DT_SPEC_GET(USER_NODE, x8h7_nss_gpios);

#if DT_NODE_HAS_PROP(USER_NODE, x8h7_req_gpios)
#define HAVE_REQ_LINE 1
static const struct gpio_dt_spec req_line =
	GPIO_DT_SPEC_GET(USER_NODE, x8h7_req_gpios);

/*
 * The back-pressure line. Asserted while the receive ring has no free slot for
 * the completion AFTER the one the engine is armed for, so the controller
 * stops starting exchanges before one arrives that could not be parsed. It
 * leads by one exchange because it cannot retract one already begun. If the
 * ring fills anyway, `arm_or_park` leaves the engine unarmed, so bytes are
 * never taken in and then discarded.
 *
 * See docs/notes/m7/x8h7_slave.md, "The back-pressure line".
 */
static const struct gpio_dt_spec flow_line =
	GPIO_DT_SPEC_GET(USER_NODE, x8h7_flow_gpios);

/* How often this side has told the controller it is not ready, and whether
 * it is saying so now, so the effect of the mechanism is a measurement
 * rather than a claim.
 *
 * NAMED FOR WHAT IT MEANS RATHER THAN FOR THE WIRE. It counted `asserts`,
 * which describes a pin being driven and leaves a reader to work out what
 * that asks for. Holding off is the thing being counted, and the controller
 * side counts the matching pauses. */
static uint32_t flow_holdoff_n;
static volatile uint8_t flow_held;

/* A deliberate hold, commanded over the link so the controller's side of the
 * mechanism can be seen to fire. Declared here rather than beside
 * `x8h7_flow_hold` below because the thread's release path has to check it:
 * releasing on handoff while a commanded hold is in force would drop the line
 * the test is waiting to observe. */
static uint32_t flow_hold_until;
static uint8_t flow_hold_active;

#else
#define HAVE_REQ_LINE 0
#endif

PINCTRL_DT_DEFINE(BUS_NODE);

#define SPI_REG ((SPI_TypeDef *)DT_REG_ADDR(BUS_NODE))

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

static void program_peripheral(SPI_TypeDef *spi);

/* ------------------------------------------------------------- buffers */

/*
 * Two sets, so the thread never writes the bytes being clocked. Which of
 * them is cached is decided below.
 */
/*
 * Buffers are sized for the maximum exchange, because the length is negotiated
 * at runtime and cannot be resized under a live controller.
 *
 * A CACHED incoming buffer must be INVALIDATED after the engine fills it and
 * before this core reads it; a cached outgoing buffer must be FLUSHED before
 * the engine reads it. Either mistake is silent, and the check field is what
 * makes it loud.
 *
 * Buffers are aligned and padded to a 32-byte cache line, so maintenance on
 * one can never discard another's bytes.
 *
 * See docs/notes/m7/x8h7_slave.md, "Buffer sizing and cache maintenance".
 */
#define XCHG_LINE    32u

/*
 * HOW MUCH THE ENGINE MOVES PER REQUEST, IN BYTES.
 *
 * One element, so single transfers rather than a burst - which is what this
 * bus has always asked for. It is a constant of its own rather than the
 * element size written twice, because the rule that matters is that it be a
 * whole number of elements and a BUILD_ASSERT cannot state that about a
 * number compared with itself.
 *
 * It was a literal 1 while an element was one byte, and a literal 1 against a
 * four-byte element is what the framework refuses.
 */
#define XCHG_BURST_BYTES  (1u * X8H7_WORD_BYTES)
/*
 * IN BYTES, AND THE MULTIPLICATION IS THE WHOLE POINT.
 * `X8H7X_EXCHANGE_MAX_WORDS` counts WORDS and the arena is carved in bytes.
 * The constant carries its unit in its name so a mix-up cannot be written
 * without the compiler naming it.
 *
 * See docs/notes/m7/x8h7_slave.md, "The stride is in bytes".
 */
#define XCHG_STRIDE \
	ROUND_UP(X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES, XCHG_LINE)

/*
 * SPLIT, AND THE SPLIT IS MEASURED. The outgoing buffer stays uncached and
 * needs no maintenance; the incoming one is cached and is invalidated before
 * each read. Caching the outgoing side measured slower, because this core
 * writes every byte of it.
 *
 * See docs/notes/m7/x8h7_slave.md, "Split caching, measured".
 */
/*
 * THE RECEIVE ARENA, carved into slots at the length in force. Static and
 * carved by hand, not taken from a heap: two ceiling-sized slots per arena,
 * divided into as many as the ring will use at shorter lengths.
 *
 * THE INVARIANT THE CARVE RESTS ON: A SLOT MAY BE LARGER THAN THE LENGTH IN
 * FORCE, NEVER SMALLER. A carve that enlarges slots must happen BEFORE the
 * length rises, and one that shrinks them only AFTER it falls. The only rise
 * is a commanded one, so `x8h7_command_exchange` arranges and refuses it.
 *
 * See docs/notes/m7/x8h7_slave.md, "The receive arena".
 */
#define RX_ARENA_BYTES (X8H7X_RX_DEPTH_MIN * XCHG_STRIDE)
#define TX_ARENA_BYTES (X8H7X_RX_DEPTH_MIN * XCHG_STRIDE)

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
static uint8_t tx_arena[TX_ARENA_BYTES] __nocache __aligned(XCHG_LINE);
static uint8_t rx_arena[RX_ARENA_BYTES] __aligned(XCHG_LINE);

static uint8_t *tx_slot_at[X8H7X_RX_DEPTH_MAX];

/* Where each slot starts, and how the arena was divided to get there. The
 * length it was divided FOR is kept so a change can be noticed: the length in
 * force is the state machine's, and these are the transport's view of it. */
static uint8_t *rx_slot_at[X8H7X_RX_DEPTH_MAX];
static uint32_t rx_stride;
/* The byte count the arena is currently divided for. 32 bits, because the
 * ceiling is 65536 bytes and a 16-bit field holds one less than that. */
static uint32_t rx_carved_for;
static uint8_t rx_slots;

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
static uint32_t recarve_n;
static uint32_t recarve_deferred_n;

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
/*
 * `len_bytes`, NOT `len`, AND 32 BITS WIDE.
 *
 * This divides an arena, so its argument has always been a byte count - but
 * it was a `uint16_t`, which held every byte count while the ceiling was
 * 65532 and holds none of 65536. A caller passing the maximum through a
 * 16-bit parameter truncates it to zero and carves nothing.
 *
 * The unit is in the name because the length the link negotiates is counted
 * in words now, and the two differ by four. Converting at the call is
 * visible; converting nowhere was not.
 */
static uint8_t rx_carve_plan(uint32_t len_bytes, uint32_t *stride_out)
{
	uint32_t stride = ROUND_UP(len_bytes, XCHG_LINE);
	uint32_t fits;

	if (stride == 0u) {
		return 0u;
	}
	fits = (uint32_t)RX_ARENA_BYTES / stride;
	if (fits < X8H7X_RX_DEPTH_MIN) {
		return 0u;
	}
	if (fits > X8H7X_RX_DEPTH_WANT) {
		fits = X8H7X_RX_DEPTH_WANT;
	}
	if (stride_out != NULL) {
		*stride_out = stride;
	}
	return (uint8_t)fits;
}

/* Divide both arenas. The caller has already had the depth accepted by both
 * rings, which is what guarantees no slot is outstanding while the addresses
 * underneath them change. */
static void rx_carve_apply(uint32_t len_bytes, uint8_t depth, uint32_t stride)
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

static struct x8h7x xchg;
static struct x8h7_stats bus_stats;
static uint32_t arm_failures;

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
static void recarve_for_length(int take_falls)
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
static uint32_t nss_edges_n;
static uint32_t spi_spurious_n;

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
static uint32_t spi_ovr_n;
static uint32_t spi_udr_n;
static uint32_t spi_fre_n;
static uint32_t spi_modf_n;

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
static uint32_t spi_resets_n;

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
static uint16_t short_armed_words;
static uint16_t short_moved_words;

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
static uint16_t first_short_armed_words;
static uint16_t first_short_moved_words;
static uint16_t first_short_in_force_words;
static uint8_t first_short_seen;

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
static uint8_t bad_hdr_first[4];
static uint8_t bad_hdr_last[4];
static uint16_t bad_hdr_first_words;
static uint16_t bad_hdr_last_words;
static uint32_t bad_hdr_n;

/*
 * Exchanges the stall path found paused rather than stopped and LEFT ALONE.
 *
 * Published because the repair is invisible otherwise: this climbing while
 * `short_exchanges` stays put is the mid-exchange refill pause being waited
 * out instead of being turned into an underrun. See the chip-select test in
 * the stall classifier.
 */
static uint32_t stall_paused_n;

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
static uint32_t stall_frozen_passes;
static uint16_t stall_last_remaining;
/* The armed count the previous poll saw, so a re-arming between two polls is
 * visible here instead of needing a store on the arming path. */
static uint16_t stall_last_armed;
static uint8_t stall_last_valid;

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
static uint32_t stall_stops;

/* Whether the length has already been judged for THIS run of frozen polls.
 * The poll count keeps climbing past the limit, and a verdict on every poll
 * past it would spend the settling window exactly as the withdrawn attempt
 * did. Cleared with the poll count, by a valid exchange. */
static uint8_t stall_gave_up;

/* Lifetime totals, for the report. `stall_frozen_n` is how often a frozen
 * count was confirmed across polls; `stall_stranded_n` how many of those cut
 * a transfer the controller still held, which is the only case that can cost
 * an exchange; `stall_giveups_n` how often this went on long enough to
 * abandon the length. */
static uint32_t stall_frozen_n;
static uint32_t stall_stranded_n;
static uint32_t stall_giveups_n;
/* Times the wedge limit was reached. With X8H7_WEDGE_RESTART at 0 this is
 * the whole effect: the condition is counted and the part keeps running, so
 * the number can be read on a link that is still up to answer it. */
static uint32_t stall_wedges_n;

/*
 * Builds asked for with no length in force yet. Published because the guard
 * that counts it is load-bearing at every startup and silent otherwise: ONE
 * is the ordinary startup call, and anything more says a build ran against an
 * uninitialized transport somewhere this does not expect. See the guard in
 * `build_into`.
 */
static uint32_t build_unsized_n;

/*
 * Exchanges whose check field disagreed. THE QUALITY MEASUREMENT: a
 * throughput figure with no error count beside it says nothing about a link
 * running faster than its vendor configured it, which is what the clock
 * change this counter precedes is for.
 */
static uint32_t check_errors_n;
static uint32_t check_dropped_n;

/*
 * Raised by the interrupt when an exchange finished; consumed by the thread.
 *
 * IT IS NOT THE RECORD OF WHAT IS WAITING, and it never could be: its limit
 * is one, so a second completion before the thread runs is absorbed. That is
 * what made the old one-deep handoff lose exchanges silently. The ring is the
 * record now, and this is only a doorbell - the thread drains the ring and
 * waits here only when the ring is empty, so an absorbed give costs nothing.
 */
static K_SEM_DEFINE(exchange_done, 0, 1);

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
static volatile uint16_t rx_len_of[X8H7X_RX_DEPTH_MAX];
static volatile uint8_t rx_bad_of[X8H7X_RX_DEPTH_MAX];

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
static uint8_t rx_parked;
static uint32_t rx_parks_n;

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
static uint32_t tx_blocked_n;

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
static uint32_t rx_dropped_n;

/*
 * Received headers declaring more than the exchange actually carried.
 *
 * THE MISMATCH COUNTER. With the check field off this is the only sign that
 * the two ends disagree about the length, so it is the one to read when a
 * link is up and delivering nothing usable.
 */
static uint32_t rx_oversize_n;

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
static uint64_t thread_cycles;

/*
 * Loop iterations, and the cycles spent in the two places the thread's work
 * actually happens. `thread_cycles / exchanges` is NOT the cost of one
 * exchange: it tracks the exchange period whenever the thread runs more or
 * less than one iteration per exchange. Iterations against exchanges, and the
 * two brackets, attribute the cost instead.
 *
 * See docs/notes/m7/x8h7_slave.md, "What the thread figure cannot say".
 */
static uint32_t thread_iters;
static uint64_t consume_cycles;
static uint64_t build_cycles;

static inline void cyc_add(uint64_t *acc, uint32_t started)
{
	*acc += (uint64_t)(uint32_t)(k_cycle_get_32() - started);
}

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
static volatile uint16_t tx_payload[X8H7X_RX_DEPTH_MAX];

/*
 * X8H7_DWT_LSU - THE CORE'S OWN LOAD-STORE STALL COUNTER, over the arming.
 * `DWT_LSUCNT` counts cycles the core waits on a load or a store, measured
 * across `arm_exchange`, which primes the transmit queue.
 *
 * IT PERTURBS WHAT IT MEASURES. A figure from this build may be compared only
 * with other lengths on the SAME image, never with another build.
 *
 * Inside the window it makes two debug-block register accesses and touches no
 * cached memory; every accumulator store happens after the enable and the
 * fence. `LSUCNT` is eight bits and wraps at 256, so a saturated arming is
 * counted in `lsu_sat` and its total is a floor. Set to 0 for the
 * uninstrumented layout.
 *
 * See docs/notes/m7/x8h7_slave.md, "The load-store stall instrument".
 */
#define X8H7_DWT_LSU 1

#if X8H7_DWT_LSU
/*
 * Armings measured, their cost in core cycles, and how much of it was spent
 * stalled on memory. Read together through `x8h7_dwt_arming`, and read as
 * DELTAS across one length's traffic rather than as lifetime totals - the
 * tool brackets a point with two reads for exactly that reason.
 */
static uint32_t dwt_arm_n;
static uint32_t dwt_arm_cyc_tot;
static uint32_t dwt_arm_cyc_max;
static uint32_t dwt_lsu_tot;
static uint32_t dwt_lsu_max;
static uint32_t dwt_lsu_sat;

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
static void dwt_lsu_init(void)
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

static const struct device *dma_tx_dev =
	DEVICE_DT_GET(DT_DMAS_CTLR_BY_NAME(BUS_NODE, tx));
static const struct device *dma_rx_dev =
	DEVICE_DT_GET(DT_DMAS_CTLR_BY_NAME(BUS_NODE, rx));

#define DMA_TX_CHANNEL DT_DMAS_CELL_BY_NAME(BUS_NODE, tx, channel)
#define DMA_RX_CHANNEL DT_DMAS_CELL_BY_NAME(BUS_NODE, rx, channel)
#define DMA_TX_SLOT    DT_DMAS_CELL_BY_NAME(BUS_NODE, tx, slot)
#define DMA_RX_SLOT    DT_DMAS_CELL_BY_NAME(BUS_NODE, rx, slot)

static struct dma_block_config tx_block;
static struct dma_block_config rx_block;
static struct dma_config tx_cfg;
static struct dma_config rx_cfg;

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
	 * which are words at a 32-bit width.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The engines count bytes".
	 */
	const uint32_t len_bytes = (uint32_t)a->len_words * X8H7_WORD_BYTES;

	/*
	 * A ZERO LENGTH IS REFUSED RATHER THAN ARMED, and this check is what
	 * licenses dropping the two `dma_start` calls below.
	 *
	 * `len_words` is `exchange_words - 1` and the smallest length either
	 * end will hold is the 64-word fallback, so it cannot be zero by any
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

	/* WORDS HERE, because this register counts data frames. The engines
	 * above were given the same number in bytes. */
	LL_SPI_SetTransferSize(spi, a->len_words);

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
static void arm_or_park(struct x8h7x_arm *a)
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
 * X8H7_ARM_ONCE - A MEASUREMENT, NOT A MODE. Leave it 0 for normal operation.
 *
 * Set to 1 and this handler only counts: one exchange is armed at startup and
 * then nothing touches the peripheral. A real header in the receive buffer
 * then clears the peripheral and blames the arming path; zeros blame the
 * configuration. Kept because it is the only way to ask that question.
 *
 * See docs/notes/m7/x8h7_slave.md, "The arm-once measurement".
 */
#define X8H7_ARM_ONCE 0

/*
 * COUNTING SLAVE-SELECT EDGES COSTS 196,500 INTERRUPTS A SECOND, SO IT IS OFF.
 *
 * The controller negates chip select once per 32-bit word, so a release says
 * nothing about an exchange ending early, and each edge enters the EXTI15_10
 * group routine, which takes a hardware semaphore per line. The peripheral is
 * in software slave-select mode and ignores the pin.
 *
 * A SWITCH AND NOT A DELETION: set it to 1 to get the counter back for a
 * diagnosis. `X8H7_ARM_ONCE` needs the edge too and turns it on by itself.
 *
 * See docs/notes/m7/x8h7_slave.md, "Counting slave-select edges".
 */
#define X8H7_NSS_COUNT 0

/*
 * THE EDGE IS WANTED BY TWO THINGS, so the brackets test this rather than
 * either switch alone: the counter above, and `X8H7_ARM_ONCE`.
 *
 * DEFINED HERE, BELOW BOTH SWITCHES AND ABOVE EVERY BRACKET THAT TESTS IT.
 * `#if` on an undefined identifier is 0 in C, so there is an `#error` on it
 * beside the handler.
 *
 * See docs/notes/m7/x8h7_slave.md, "Where the edge switch is defined".
 */
#define X8H7_NSS_IRQ (X8H7_NSS_COUNT || X8H7_ARM_ONCE)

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

static void x8h7_spi_isr(const void *arg)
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

	/* Both read BEFORE the call below, which is what advances them. */
	finished_tx = xchg.tx_slot;
	finished_rx = xchg.rx_slot;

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
static struct gpio_callback nss_cb;

static void nss_rising(const struct device *port, struct gpio_callback *cb,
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

#define SLAVE_STACK 2048
#define SLAVE_PRIORITY 3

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
static Z_KERNEL_STACK_DEFINE_IN(slave_stack, SLAVE_STACK,
				__attribute__((section(".dtcm_noinit"))));
static struct k_thread slave_thread;

/*
 * Build a superframe into a buffer set and declare the maximum payload.
 *
 * THE DECLARED LENGTH IS ALWAYS THE MAXIMUM, which is what keeps every
 * exchange the same size, so the next one can be armed without reading the
 * bytes that just arrived. The subframes are self-delimiting, so the trailing
 * zeros are simply not subframes.
 */
static uint16_t build_into(uint8_t which)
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
static void xchg_note_valid(void)
{
	unsigned int key = irq_lock();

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

static int xchg_rx_take(uint8_t *slot, uint16_t *len, uint8_t *bad)
{
	unsigned int key = irq_lock();
	int got = x8h7x_rx_take(&xchg, slot);

	if (got) {
		/* Read under the same lock as the take, so the descriptor
		 * cannot be the next exchange's by the time it is used. */
		*len = rx_len_of[*slot];
		*bad = rx_bad_of[*slot];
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

static uint32_t stalls_n;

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

static void slave_loop(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		uint8_t done;
		uint8_t bad;
		uint16_t done_len;
		uint16_t built;
		uint16_t their_payload = 0;
		uint32_t work_started;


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
		if (!xchg_rx_take(&done, &done_len, &bad)) {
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
		if (done_len > 0u) {
			/*
			 * `done_len` IS IN WORDS AND THIS CALL TAKES BYTES.
			 * Invalidating too short a range leaves the rest of
			 * the exchange read from whatever the cache still
			 * held, and nothing on this core reads an exchange end
			 * to end to notice.
			 *
			 * See docs/notes/m7/x8h7_slave.md, "Invalidating in bytes".
			 */
			sys_cache_data_invd_range(
				rx_slot_at[done],
				ROUND_UP((uint32_t)done_len * X8H7_WORD_BYTES,
					 XCHG_LINE));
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
		}

		cyc_add(&thread_cycles, work_started);
	}
}

/* ---------------------------------------------------------------- startup */

static int configure_peripheral(void)
{
	SPI_TypeDef *spi = SPI_REG;
	struct stm32_pclken pclken[] = STM32_DT_CLOCKS(BUS_NODE);
	const struct device *clk = DEVICE_DT_GET(STM32_CLOCK_CONTROL_NODE);
	int rc;

	/*
	 * The bus clock, and then the kernel clock source. The second entry
	 * matters: the silicon's device tree points this peripheral's kernel
	 * clock at a phase-locked loop, this board runs none, and selecting an
	 * absent source is what made the stock driver refuse to initialize at
	 * all. The board device tree re-points it; this applies that choice.
	 */
	rc = clock_control_on(clk, (clock_control_subsys_t)&pclken[0]);
	if (rc < 0) {
		return rc;
	}
	if (ARRAY_SIZE(pclken) > 1) {
		rc = clock_control_configure(clk,
					     (clock_control_subsys_t)&pclken[1],
					     NULL);
		if (rc < 0) {
			return rc;
		}
	}

	rc = pinctrl_apply_state(PINCTRL_DT_DEV_CONFIG_GET(BUS_NODE),
				 PINCTRL_STATE_DEFAULT);
	if (rc < 0) {
		return rc;
	}

	program_peripheral(spi);
	return 0;
}

/*
 * THE PERIPHERAL'S OWN REGISTERS, apart from its clocks and pins, so the
 * same writes serve the start and the reset `arm_exchange` makes after an
 * overrun. Everything the block's reset returns to its reset value and the
 * arming path does not write itself is here.
 */
static void program_peripheral(SPI_TypeDef *spi)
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
}

static int configure_dma(void)
{
	/*
	 * THE RULE THE FRAMEWORK ENFORCES AT RUN TIME, ASSERTED AT BUILD TIME.
	 *
	 * It refuses a configuration whose burst length is not a whole number
	 * of elements, and that refusal reaches nobody: this function returns
	 * -EIO, the caller returns it, and the part comes up with an unarmed
	 * engine and no fault - which looks like a dead wire from every other
	 * vantage point. Stating it here turns the same mistake into a build
	 * failure that names the two numbers.
	 */
	BUILD_ASSERT(XCHG_BURST_BYTES % X8H7_WORD_BYTES == 0u,
		     "the burst length must be a whole number of elements, or "
		     "the engine configuration is refused and the part comes "
		     "up unarmed with nothing to report");

	if (!device_is_ready(dma_tx_dev) || !device_is_ready(dma_rx_dev)) {
		return -ENODEV;
	}

	/*
	 * Configured ONCE, here. Everything on the arming path afterwards is
	 * `dma_reload`, which changes address and length on an already
	 * configured channel. That distinction is the point of this file: a
	 * full reconfiguration between exchanges does not finish before the
	 * controller's next falling edge, so the exchange after it opens with
	 * an unarmed engine.
	 */
	tx_block.source_address = (uint32_t)&tx_arena[0];
	tx_block.dest_address = (uint32_t)LL_SPI_DMA_GetTxRegAddr(SPI_REG);
	tx_block.block_size = X8H7_HDR_BYTES;
	tx_block.source_addr_adj = DMA_ADDR_ADJ_INCREMENT;
	tx_block.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;

	tx_cfg.dma_slot = DMA_TX_SLOT;
	tx_cfg.channel_direction = MEMORY_TO_PERIPHERAL;
	/*
	 * THE ELEMENT SIZE FOLLOWS THE PERIPHERAL'S DATA WIDTH, and it has to.
	 *
	 * The peripheral presents one word per data register access at a
	 * 32-bit width, so an engine configured for single bytes would read a
	 * quarter of each word and the transfer would be silently wrong rather
	 * than refused. These were 1 while the width was 8 bits.
	 *
	 * X8H7_WORD_BYTES rather than a literal 4, so a width change moves
	 * both this and the length arithmetic from one constant.
	 */
	tx_cfg.source_data_size = X8H7_WORD_BYTES;
	tx_cfg.dest_data_size = X8H7_WORD_BYTES;
	/*
	 * THE BURST LENGTH IS IN BYTES, NOT IN TRANSFERS. The framework
	 * refuses a burst that is not a whole number of elements:
	 *
	 *     if (z_burst % z_size != 0) { return -ENOTSUP; }
	 *
	 * and that refusal leaves the part unarmed with nothing to report.
	 * Written as the element size so the quotient is 1, single transfers,
	 * whatever the width becomes.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The burst length is in bytes".
	 */
	tx_cfg.source_burst_length = XCHG_BURST_BYTES;
	tx_cfg.dest_burst_length = XCHG_BURST_BYTES;
	tx_cfg.block_count = 1;
	tx_cfg.head_block = &tx_block;
	tx_cfg.complete_callback_en = 0;

	rx_block.source_address = (uint32_t)LL_SPI_DMA_GetRxRegAddr(SPI_REG);
	rx_block.dest_address = (uint32_t)&rx_arena[0];
	rx_block.block_size = X8H7_HDR_BYTES;
	rx_block.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	rx_block.dest_addr_adj = DMA_ADDR_ADJ_INCREMENT;

	rx_cfg.dma_slot = DMA_RX_SLOT;
	rx_cfg.channel_direction = PERIPHERAL_TO_MEMORY;
	/* The same word width as the transmit side above, for the same
	 * reason: the peripheral moves a word per access now. */
	rx_cfg.source_data_size = X8H7_WORD_BYTES;
	rx_cfg.dest_data_size = X8H7_WORD_BYTES;
	/* Bytes, like the transmit side above and for the same reason. */
	rx_cfg.source_burst_length = XCHG_BURST_BYTES;
	rx_cfg.dest_burst_length = XCHG_BURST_BYTES;
	rx_cfg.block_count = 1;
	rx_cfg.head_block = &rx_block;
	rx_cfg.complete_callback_en = 0;

	if (dma_config(dma_tx_dev, DMA_TX_CHANNEL, &tx_cfg) < 0) {
		return -EIO;
	}
	if (dma_config(dma_rx_dev, DMA_RX_CHANNEL, &rx_cfg) < 0) {
		return -EIO;
	}
	return 0;
}

int x8h7_bus_start(void)
{
	struct x8h7x_arm first;
	uint32_t stride = 0;
	uint8_t depth;
	int rc;

	/*
	 * CARVE BEFORE ANYTHING ELSE, because `configure_dma` below hands the
	 * engine an address out of the arena and the first arming hands it a
	 * slot. A build whose arena cannot hold two slots at the boot length
	 * is a build that cannot run at all, so it is refused here rather than
	 * left to arm a null pointer.
	 */
	/*
	 * CARVED FOR THE CEILING, NOT FOR THE LENGTH AT BOOT, so that the
	 * division holds for every length that can ever come into force. A
	 * division made for the boot length would have to change when the
	 * length did, and that is the thing that cannot be made safe - see
	 * the note in `arm_or_park`.
	 */
	/* The ceiling in BYTES, and the 16-bit casts that used to be here
	 * truncated 65536 to zero - which carves nothing and reports it as a
	 * depth of zero, so the failure at least announced itself. */
	depth = rx_carve_plan(X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES, &stride);
	if (depth == 0u) {
		return -ENOMEM;
	}
	rx_carve_apply(X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES, depth, stride);

	rc = configure_peripheral();
	if (rc < 0) {
		return rc;
	}

#if X8H7_DWT_LSU
	/* Before the first arming, which is the first thing measured. */
	dwt_lsu_init();
#endif

	rc = configure_dma();
	if (rc < 0) {
		return rc;
	}

	if (!gpio_is_ready_dt(&nss)) {
		return -ENODEV;
	}
#if HAVE_REQ_LINE
	if (!gpio_is_ready_dt(&req_line)) {
		return -ENODEV;
	}
	/* Refused rather than skipped: a flow-control line that was never
	 * configured reads as "always clear to send" at the controller, so a
	 * silent failure here would remove the back pressure and leave the
	 * drop path exactly as it was, with nothing said. */
	if (!gpio_is_ready_dt(&flow_line)) {
		return -ENODEV;
	}
	if (gpio_pin_configure_dt(&flow_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
	}

	if (gpio_pin_configure_dt(&req_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
	}
#endif

	/*
	 * BUILD BEFORE ARMING. The controller can clock an exchange at any
	 * moment after this point, and an unbuilt buffer would be transmitted
	 * as a superframe whose header and body disagree - which nothing in
	 * this protocol can detect, since its only checksum covers the length.
	 */
	/* Nothing to ask for yet: the request line is for a reply waiting to
	 * go out, and at startup there is none. */
	(void)build_into(0);
	x8h7x_init(&xchg, &first);
	/*
	 * The ring takes the minimum at init, because it owns no memory and
	 * cannot know what the carve above produced. Told here, before the
	 * first arming, so the depth in force and the slots that exist are the
	 * same number from the first exchange onward.
	 */
	if (x8h7x_rx_depth(&xchg, rx_slots) != 1) {
		return -EINVAL;
	}
	if (x8h7x_tx_depth(&xchg, rx_slots) != 1) {
		return -EINVAL;
	}

	/*
	 * The edge, configured WITHOUT touching the pin's mode. Note there is
	 * no `gpio_pin_configure_dt` on this pin anywhere in this file: that
	 * call would re-mux it from slave-select to a plain input and take the
	 * framing away from the peripheral. Checked in `gpio_stm32.c`, which
	 * programs only the interrupt controller here.
	 */
#if X8H7_NSS_IRQ
	gpio_init_callback(&nss_cb, nss_rising, BIT(nss.pin));
	rc = gpio_add_callback(nss.port, &nss_cb);
	if (rc < 0) {
		return rc;
	}
	/*
	 * THE PHYSICAL rising edge, which is chip select being released.
	 *
	 * `GPIO_INT_EDGE_RISING` does not carry `GPIO_INT_LEVELS_LOGICAL`, and
	 * the framework applies the active-low inversion only when that bit is
	 * present - so declaring this pin active-low in the device tree does
	 * not flip the trigger. Confirmed in silicon rather than read off the
	 * header: `EXTI_RTSR1` bit 15 set, `EXTI_FTSR1` bit 15 clear.
	 */
	rc = gpio_pin_interrupt_configure_dt(&nss, GPIO_INT_EDGE_RISING);
	if (rc < 0) {
		return rc;
	}
#else
	/*
	 * NOT CONFIGURED AT ALL, rather than configured and ignored. See
	 * X8H7_NSS_COUNT: this edge arrives once per 32-bit word, so the
	 * handler ran 196,500 times a second at the fallback length to keep a
	 * counter no decision reads.
	 *
	 * THE PIN IS STILL AN INPUT AND IS STILL READ. `stall_reason` samples
	 * its level, and nothing here re-muxes it - the note above is about
	 * why there is no `gpio_pin_configure_dt` on this pin anywhere in this
	 * file. Only the interrupt is gone.
	 *
	 * AND BECAUSE IT IS NEVER CONFIGURED, ITS ACTIVE-LOW FLAG IS NEVER
	 * APPLIED: `gpio_pin_get_dt` on it returns the physical level. Read it
	 * raw and treat low as asserted, as `stall_reason` now does.
	 */
#endif

	/*
	 * The peripheral's own interrupt, which is what drives the exchange
	 * cycle. Connected before the first arming, because `arm_exchange`
	 * enables the completion interrupt and a pending one with no handler
	 * installed would fault.
	 */
	IRQ_CONNECT(DT_IRQN(BUS_NODE), DT_IRQ(BUS_NODE, priority),
		    x8h7_spi_isr, NULL, 0);
	irq_enable(DT_IRQN(BUS_NODE));

	arm_or_park(&first);

	k_thread_create(&slave_thread, slave_stack,
			K_THREAD_STACK_SIZEOF(slave_stack), slave_loop,
			NULL, NULL, NULL, SLAVE_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&slave_thread, "x8h7_slave");
	return 0;
}

const struct x8h7x_stats *x8h7_xchg_stats(void)
{
	return &xchg.stats;
}

/*
 * Ring the bus thread's doorbell because an answer was queued from outside
 * it. Callable from any context, interrupt handlers included. The thread
 * finds no exchange behind the ring and treats it as a kick: see the take in
 * slave_loop(). A ring absorbed by the semaphore's limit loses nothing,
 * because the thread is already due to wake.
 */
void x8h7_bus_kick(void)
{
	k_sem_give(&exchange_done);
}

uint32_t x8h7_arm_failures(void)
{
	return arm_failures;
}

/* The peripheral's own fault flags, apart rather than lumped. See the
 * declarations for which repair each one points at. */
uint32_t x8h7_spi_spurious(void)
{
	return spi_spurious_n;
}

uint32_t x8h7_spi_ovr(void)
{
	return spi_ovr_n;
}

uint32_t x8h7_spi_udr(void)
{
	return spi_udr_n;
}

/* Resets of the peripheral after an overrun. See `spi_ovr_since_arm`. */
uint32_t x8h7_spi_resets(void)
{
	return spi_resets_n;
}

uint32_t x8h7_spi_fre(void)
{
	return spi_fre_n;
}

uint32_t x8h7_spi_modf(void)
{
	return spi_modf_n;
}

/* What the last short exchange was armed for and what it moved, in words. */
uint16_t x8h7_short_armed_words(void)
{
	return short_armed_words;
}

uint16_t x8h7_short_moved_words(void)
{
	return short_moved_words;
}

/* The first short exchange since boot, which the recovery cannot overwrite.
 * See first_short_armed_words for what the three numbers decide. */
uint16_t x8h7_first_short_armed_words(void)
{
	return first_short_armed_words;
}

uint16_t x8h7_first_short_moved_words(void)
{
	return first_short_moved_words;
}

uint16_t x8h7_first_short_in_force_words(void)
{
	return first_short_in_force_words;
}

/*
 * The failing headers, handed over as the 32-bit words they were read as so
 * one accessor carries all four bytes. Little-endian, so the `size` field is
 * the low half and its check the high half - which is the comparison the
 * reader of this number is making.
 */
uint32_t x8h7_bad_hdr_first(void)
{
	return (uint32_t)bad_hdr_first[0] |
	       ((uint32_t)bad_hdr_first[1] << 8) |
	       ((uint32_t)bad_hdr_first[2] << 16) |
	       ((uint32_t)bad_hdr_first[3] << 24);
}

uint32_t x8h7_bad_hdr_last(void)
{
	return (uint32_t)bad_hdr_last[0] |
	       ((uint32_t)bad_hdr_last[1] << 8) |
	       ((uint32_t)bad_hdr_last[2] << 16) |
	       ((uint32_t)bad_hdr_last[3] << 24);
}

uint16_t x8h7_bad_hdr_first_words(void)
{
	return bad_hdr_first_words;
}

uint16_t x8h7_bad_hdr_last_words(void)
{
	return bad_hdr_last_words;
}

uint32_t x8h7_bad_hdr_count(void)
{
	return bad_hdr_n;
}

/*
 * WHETHER A SHORT EXCHANGE HAS HAPPENED AT ALL, which the three figures
 * above cannot say for themselves.
 *
 * `first_short_moved_words` is 0 before the first short exchange and was
 * also 0 at the first one measured on 2026-12-04 - an exchange armed for 63
 * words that moved none. So the reading and the initial value are the same
 * number, and a reader of that field alone cannot tell a link that has never
 * cut an exchange short from one whose first failure moved nothing. The verb
 * prints the group as a word rather than a number when this returns 0.
 */
int x8h7_short_seen(void)
{
	return first_short_seen ? 1 : 0;
}

/* Exchanges found paused mid-transfer and left alone. See stall_paused_n. */
uint32_t x8h7_stall_paused(void)
{
	return stall_paused_n;
}

/* Builds asked for before any length was in force. One is startup. */
uint32_t x8h7_build_unsized(void)
{
	return build_unsized_n;
}

/*
 * The wedge path's two figures, which are read together or not at all.
 *
 * `frozen` is how often an outstanding count was confirmed stopped across
 * consecutive polls - the repair working. `stranded` is how many of those cut
 * a transfer the controller still held, which is the only case that can cost
 * an exchange and should be zero on a healthy link. `giveups` is how often a
 * frozen run went on long enough to abandon the length.
 *
 * Frozen climbing with the other two at zero is the ordinary cost of a length
 * change. `stranded` climbing is the wedge being broken, and it should be
 * accompanied by one short exchange each.
 */
/*
 * The arming's cost and how much of it was memory stall. Zero everywhere when
 * X8H7_DWT_LSU is 0, which is how a reader tells "not instrumented" from
 * "instrumented and nothing stalled".
 *
 * READ AS DELTAS over one length's traffic. A lifetime total mixes every
 * length the link has carried, and the length is the axis the defect lives
 * on. See X8H7_DWT_LSU for why figures from two different IMAGES may not be
 * compared at all.
 */
void x8h7_dwt_arming(uint32_t *n, uint32_t *cyc_tot, uint32_t *cyc_max,
		     uint32_t *lsu_tot, uint32_t *lsu_max, uint32_t *lsu_sat)
{
#if X8H7_DWT_LSU
	if (n != NULL) {
		*n = dwt_arm_n;
	}
	if (cyc_tot != NULL) {
		*cyc_tot = dwt_arm_cyc_tot;
	}
	if (cyc_max != NULL) {
		*cyc_max = dwt_arm_cyc_max;
	}
	if (lsu_tot != NULL) {
		*lsu_tot = dwt_lsu_tot;
	}
	if (lsu_max != NULL) {
		*lsu_max = dwt_lsu_max;
	}
	if (lsu_sat != NULL) {
		*lsu_sat = dwt_lsu_sat;
	}
#else
	if (n != NULL) {
		*n = 0u;
	}
	if (cyc_tot != NULL) {
		*cyc_tot = 0u;
	}
	if (cyc_max != NULL) {
		*cyc_max = 0u;
	}
	if (lsu_tot != NULL) {
		*lsu_tot = 0u;
	}
	if (lsu_max != NULL) {
		*lsu_max = 0u;
	}
	if (lsu_sat != NULL) {
		*lsu_sat = 0u;
	}
#endif
}

/*
 * Times the wedge limit was reached. Reported by the `dwt` verb rather than
 * by `wire`, which has 133 bytes of its one-frame cap left and has already
 * overflowed once.
 */
uint32_t x8h7_stall_wedges(void)
{
	return stall_wedges_n;
}

/*
 * WHAT THE CLASSIFIER ACTUALLY SEES, published because its premise is in
 * doubt and no counter could show it.
 *
 * `edges` is chip-select RELEASES - physical rising edges on an active-low
 * line - and it was incremented by `nss_rising` and read by NOTHING until
 * 2026-12-05. A counter nothing reads is the defect this tree keeps finding
 * in itself; this one happens to be the single number that says whether the
 * controller releases chip select between transfers at all.
 *
 * `armed` and `remaining` are the last pair the stall classifier sampled. The
 * classifier declares a stop when remaining sits strictly between zero and
 * armed and does not move, and on an idle link at a 32 MHz core it declares
 * them continuously - so either the controller leaves a transfer part-clocked
 * forever, or these registers do not mean what the classifier assumes. The
 * pair is published so that can be read rather than argued.
 */
/*
 * WHETHER THE EDGE COUNT MEANS ANYTHING IN THIS BUILD.
 *
 * `nss_edges_n` is zero when the interrupt that increments it is compiled
 * out, and a counter reading zero because nothing touches it is the false
 * clean this project keeps paying for. So the verb asks here and prints a
 * word rather than a number when the answer is no. See X8H7_NSS_COUNT.
 */
int x8h7_nss_counted(void)
{
	return X8H7_NSS_IRQ ? 1 : 0;
}

void x8h7_stall_seen(uint32_t *edges, uint32_t *armed, uint32_t *remaining)
{
	if (edges != NULL) {
		*edges = nss_edges_n;
	}
	if (armed != NULL) {
		*armed = stall_last_armed;
	}
	if (remaining != NULL) {
		*remaining = stall_last_remaining;
	}
}

void x8h7_stall_wedge(uint32_t *frozen, uint32_t *stranded, uint32_t *giveups)
{
	if (frozen != NULL) {
		*frozen = stall_frozen_n;
	}
	if (stranded != NULL) {
		*stranded = stall_stranded_n;
	}
	if (giveups != NULL) {
		*giveups = stall_giveups_n;
	}
}

/*
 * Exchanges the peripheral's check field rejected, and how many payloads were
 * dropped as a result. The two are reported separately rather than as one
 * number: they differ when a rejected exchange was also short, and a single
 * figure would hide which of the two happened.
 */
void x8h7_check_counts(uint32_t *errors, uint32_t *dropped)
{
	if (errors != NULL) {
		*errors = check_errors_n;
	}
	if (dropped != NULL) {
		*dropped = check_dropped_n;
	}
}

/* Which check field this image was built with, so the report says what it
 * measured rather than leaving a zero to be read as "no errors". */
int x8h7_check_field(void)
{
	return X8H7_CHECK_FIELD;
}

/* The exchange length in force, which is what the other end has to be
 * clocking. Reported rather than assumed, because a reader that assumes it
 * derives every rate from a length that may not be the one running - which
 * has already produced one wrong measurement on this bench. */
/*
 * THE UNIT BOUNDARY IS HERE, and it is deliberately one place.
 *
 * Inside, the length is a word count: that is what both memory-access
 * engines are programmed with, what the burst arithmetic divides, and what a
 * 16-bit field can still hold now that the ceiling is 65536 bytes.
 *
 * Outside, it is bytes. The controller's module parameter is called
 * `exchange_bytes` and holds bytes, every tool and document on this bench
 * uses that name, and `establish` in tools/linktable.py parses this verb's
 * `exchange_bytes` key to confirm the two ends agree. Renaming a published
 * interface to carry a different unit is the defect patch 0011 exists to
 * undo; keeping the name and the unit together, and converting once, is not.
 *
 * So both are reported, and the names say which is which.
 */
uint16_t x8h7_exchange_words(void)
{
	return x8h7x_exchange_words(&xchg);
}

/*
 * THIS TRUNCATES AT THE CEILING AND THAT IS A KNOWN, OPEN FAULT. At 16384
 * words the length is 65536 BYTES, one past what 16 bits hold, so this returns
 * 0. Widening this return alone is not the fix; the ceiling needs a pass that
 * follows every byte-valued length through both trees.
 *
 * See docs/notes/m7/x8h7_slave.md, "Byte length truncation at the ceiling".
 */
uint32_t x8h7_exchange_bytes(void)
{
	return (uint32_t)x8h7x_exchange_words(&xchg) * X8H7_WORD_BYTES;
}

/*
 * The two counters that say a length disagreement is happening, as opposed to
 * the link merely being noisy.
 *
 * `oversize` is a header declaring more than its exchange carried, which with
 * the check field off is the only evidence of a length mismatch this side can
 * get.
 *
 * `dropped` IS NO LONGER A MEASUREMENT AND IS NOT TO BE READ AS ONE. It used
 * to count completed exchanges whose payload was overwritten before anything
 * parsed it, which was a real path with a real rate - and the receive ring
 * closed it by not arming the engine when there is nowhere to put an
 * exchange, so the bytes are never taken in at all. What is left is a trap on
 * a return no completion can produce. ZERO IS THE ONLY VALUE IT HAS, and a
 * nonzero one is a defect in this transport rather than a busy link.
 *
 * `parked` is the honest figure beside it: times the consumer was the limit
 * and this side stopped being ready, which is back pressure working and costs
 * throughput rather than data.
 */
void x8h7_rx_counts(uint32_t *oversize, uint32_t *dropped, uint32_t *parked)
{
	if (oversize != NULL) {
		*oversize = rx_oversize_n;
	}
	if (dropped != NULL) {
		*dropped = rx_dropped_n;
	}
	if (parked != NULL) {
		*parked = rx_parks_n;
	}
}

/*
 * The outgoing ring, reported in the same shape as the incoming one so the
 * two directions can be read side by side.
 *
 * THE DIRECTIONS ARE NOT INDEPENDENT, which is what these numbers are for.
 * One exchange carries both at once, so whichever side runs out of slots
 * first stops the other: a receive consumer that falls behind parks the
 * engine and then this side cannot send either, and a producer with every
 * slot built waits on the same wire. Reading one direction's figures alone
 * says nothing about which of the two was the limit.
 */
void x8h7_tx_ring(uint32_t *depth, uint32_t *full, uint32_t *free_slots,
		  uint32_t *high, uint32_t *empty, uint32_t *blocked)
{
	if (depth != NULL) {
		*depth = xchg.tx_depth;
	}
	if (full != NULL) {
		*full = xchg.tx_full;
	}
	if (free_slots != NULL) {
		unsigned int key = irq_lock();

		*free_slots = x8h7x_tx_free(&xchg);
		irq_unlock(key);
	}
	if (high != NULL) {
		*high = xchg.stats.tx_high;
	}
	if (empty != NULL) {
		*empty = xchg.stats.tx_empty;
	}
	if (blocked != NULL) {
		*blocked = tx_blocked_n;
	}
}

/*
 * Whether the other core was started by hardware, and whether this build
 * released it.
 *
 * REPORTED BECAUSE THE CONFIGURATION CANNOT SETTLE IT. Zephyr's own
 * initialization releases the other core whenever the BCM4 option byte is
 * set, regardless of CONFIG_STM32H7_BOOT_M4_AT_INIT, which governs only the
 * case where hardware did NOT start it. So "the other core is halted" is a
 * claim about an option byte, and an option byte is not something a build can
 * assert - see the long note in prj.conf.
 */
void x8h7_m4_state(int *bcm4, int *released)
{
	int set;

	/* The mirror reads 0 with the SYSCFG clock off; see m7/src/m4link.c. */
	LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_SYSCFG);
	set = (SYSCFG->UR1 & SYSCFG_UR1_BCM4) ? 1 : 0;

	if (bcm4 != NULL) {
		*bcm4 = set;
	}
	if (released != NULL) {
		/*
		 * Zephyr locks the stop-mode semaphore to release the other
		 * core when BCM4 is set. If it is clear, this build does not
		 * force a boot - CONFIG_STM32H7_BOOT_M4_AT_INIT is off - so
		 * nothing started it.
		 */
		*released = set;
	}
}

/*
 * How the receive ring is divided and how much of it has ever been needed.
 *
 * REPORTED RATHER THAN DERIVED, because a reader cannot compute it. The depth
 * is the arena divided by the length in force and capped by what the ring will
 * use, so it changes when the length does - and anyone working it out from
 * X8H7X_RX_DEPTH_WANT would be wrong at every length where the arena binds
 * first.
 *
 * `high` IS THE ONE TO WATCH. A passing run says nothing about how much of
 * the depth was used; a high-water mark that sits at 1 says the consumer never
 * fell behind, and one that reaches `depth` says the next increment of load is
 * where exchanges start being held off - which is the warning that arrives
 * before a drop would have.
 */
void x8h7_rx_ring(uint32_t *depth, uint32_t *stride, uint32_t *free_slots,
		  uint32_t *high)
{
	if (depth != NULL) {
		*depth = rx_slots;
	}
	if (stride != NULL) {
		*stride = rx_stride;
	}
	if (free_slots != NULL) {
		unsigned int key = irq_lock();

		*free_slots = x8h7x_rx_free(&xchg);
		irq_unlock(key);
	}
	if (high != NULL) {
		*high = xchg.stats.rx_high;
	}
}

/*
 * The arena: the memory RESERVED for the ring, not the memory it uses.
 *
 * It is sized so that the largest negotiable exchange still divides into the
 * minimum depth, so at any shorter length most of it is idle - 4 KB of ring
 * inside 128 KB of reserve at the 1024 bytes this link runs. That is not
 * waste being reported as a figure of merit: it is the price of the exchange
 * length being negotiable at all, and it is exactly what the two
 * ceiling-sized buffers it replaces cost.
 *
 * NOT COMPARABLE TO THE CONTROLLER'S `ui_rx_bytes`, and the report says so
 * where a reader meets both. This is whole exchanges on their way INTO this
 * side's parser; that is payload the controller has already parsed OUT of
 * exchanges and queued for a userspace reader.
 *
 * BOTH ARENAS ARE THIS SIZE and are divided identically, so one figure
 * describes the memory each direction has.
 */
uint32_t x8h7_rx_arena_bytes(void)
{
	return (uint32_t)RX_ARENA_BYTES;
}

/*
 * Confirmed stalls recovered: exchanges that began, stopped part way, and
 * were re-armed at the fallback by the thread rather than by a completion
 * that was never coming.
 *
 * READ IT BESIDE `size_reverts`. A revert with no stall is a length that was
 * wrong and detected by the check field; a stall is a length that was wrong
 * in the direction where nothing completes, which is the case the run of
 * invalid exchanges cannot count.
 */
uint32_t x8h7_stalls(void)
{
	return stalls_n;
}

/*
 * Times the back-pressure line was asserted, and whether it is asserted now.
 *
 * REPORTED BECAUSE NOTHING ELSE OBSERVES IT. The controller's driver ignores
 * this pin today, so without a counter the only observable effect of the
 * mechanism would be the drop count staying at zero - which it already does,
 * for a different reason. This number says the firmware asserted back
 * pressure N times; comparing it against the controller's behavior is what
 * shows whether the other half is listening.
 */
uint32_t x8h7_flow_holdoff(void)
{
	return flow_holdoff_n;
}

/* Re-divisions applied, and the times one was wanted while a ring was busy.
 * Both, for the reason their declarations give: the first alone cannot say
 * whether the mechanism never needed to run or never managed to. */
void x8h7_recarve(uint32_t *applied, uint32_t *deferred)
{
	if (applied != NULL) {
		*applied = recarve_n;
	}
	if (deferred != NULL) {
		*deferred = recarve_deferred_n;
	}
}

int x8h7_flow_held(void)
{
	return (int)flow_held;
}

/*
 * Hold the back-pressure line asserted for a while, on command.
 *
 * THIS EXISTS BECAUSE THE MECHANISM IS OTHERWISE UNTESTABLE FROM OUTSIDE: in
 * normal running the line is asserted far too briefly for the controller ever
 * to find it, so a zero wait count proves nothing. Holding it longer than one
 * transfer interval forces the question.
 *
 * IT DOES NOT TOUCH THE HANDOFF, so no data is at risk while it is held.
 * Bounded at five seconds.
 *
 * See docs/notes/m7/x8h7_slave.md, "The commanded hold".
 */
#define X8H7_FLOW_HOLD_MS_MAX   5000u

/*
 * A TIMER, NOT A POLL IN THE THREAD LOOP. The thread runs when an exchange
 * completes or its stall wait expires, and a held line is what stops exchanges
 * completing, so a release from the thread would wait on the very thing the
 * hold prevents.
 *
 * See docs/notes/m7/x8h7_slave.md, "Releasing a hold on a timer".
 */
static void flow_hold_expired(struct k_timer *t)
{
	ARG_UNUSED(t);

	flow_hold_active = 0u;
	flow_hold_until = 0u;
	/* Only if the handoff is not itself holding the line, or this would
	 * release back pressure that is doing its real job. */
	if (!flow_held) {
		gpio_pin_set_dt(&flow_line, 0);
	}
}

static K_TIMER_DEFINE(flow_hold_timer, flow_hold_expired, NULL);

int x8h7_flow_hold(uint32_t ms)
{
	if (ms > X8H7_FLOW_HOLD_MS_MAX) {
		return 0;
	}

	if (ms == 0u) {
		k_timer_stop(&flow_hold_timer);
		flow_hold_expired(NULL);
		return 1;
	}

	flow_hold_until = k_uptime_get_32() + ms;
	flow_hold_active = 1u;
	flow_holdoff_n++;
	gpio_pin_set_dt(&flow_line, 1);
	k_timer_start(&flow_hold_timer, K_MSEC(ms), K_NO_WAIT);
	return 1;
}

int x8h7_flow_hold_remaining(void)
{
	if (!flow_hold_active) {
		return 0;
	}
	return (int)(flow_hold_until - k_uptime_get_32());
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
