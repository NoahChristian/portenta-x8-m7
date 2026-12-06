/*
 * x8h7_xchg - the slave side of a SINGLE-PHASE exchange, as a state machine.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHY THIS REPLACES x8h7_phase. That module implements the protocol
 * document's two-phase exchange - four header bytes clocked under one
 * slave-select assertion, then the payload under a second - and re-arms the
 * peripheral in the window between them. This one implements what the Linux
 * driver on this board actually does: ONE transfer per exchange, of a length
 * both ends agree on and can renegotiate.
 *
 * WHY ONE PHASE, AND THE REASON IS NOT THE ONE THIS COMMENT USED TO GIVE.
 *
 * It said the application processor's bus controller costs about 216 us per
 * transfer "charged per TRANSFER regardless of its length", so two phases
 * would charge it twice per exchange. That premise was measured at a 256-byte
 * exchange and read as a fixed cost. Fitting three later points says it is
 * not: the cost is about 0.93 us per BYTE at 25 MHz with an intercept near
 * zero, and the fixed part was never 216 - it is around 62. See
 * docs/MEASURED.md, 2026-12-01.
 *
 * One phase is still right, and the surviving reason is the paragraph below
 * rather than the arithmetic above: it retires the most delicate code in the
 * tree. The residual per-transfer cost of ~62 us does still make two phases
 * dearer, by that much per exchange rather than by 216.
 *
 * Two phases need the
 * peripheral re-armed inside the gap the document describes as "before the
 * 2nd CS falling edge", and getting that wrong is what caught three of four
 * header bytes on hardware - TSIZE 4, CTSIZE 1 - and then waited forever.
 * One phase needs one arming per exchange, with a whole slave-select
 * assertion of margin.
 *
 * x8h7_phase.{c,h} and its selftest are KEPT IN THE TREE, unreferenced. The
 * two-phase shape is what the published document specifies, so a future
 * driver revision could require it, and the cost of rebuilding that machinery
 * is higher than the cost of carrying it.
 *
 * WHAT IT MODELS
 *
 *     CS falls -> N bytes, full duplex -> CS rises
 *
 * with N agreed by both sides in advance - NEGOTIABLE AT RUNTIME, not fixed
 * at build time, which is what the length-in-force machinery below is for.
 * This side must have the peripheral armed before each falling edge, which it
 * cannot predict, so the arming happens as soon as the previous exchange
 * finishes.
 *
 * WHAT TELLS IT AN EXCHANGE FINISHED: the peripheral's own end-of-transfer
 * interrupt, raised once it has moved the frames it was armed for. NOT the
 * slave-select edge. The edge was used for this and it was the defect -
 * measured 2026-11-29, the controller had already begun the next exchange
 * before the edge handler reached its first register read two times in three,
 * so re-arming there tore down a transfer that was still running. End of
 * transfer cannot fire part way through one, because it is the end of one.
 *
 * TWO BUFFER SETS, AND WHY. The set being clocked cannot be the set being
 * built into, because the controller may begin the next exchange immediately
 * and does not wait for a thread to be scheduled. So one set is armed while
 * the protocol layer fills the other, and they swap only when the fill is
 * declared complete.
 *
 * NO HARDWARE IN HERE. The register writes live in m7/src and do as little
 * thinking as possible; the decisions live here where they can be tested on
 * a host. That split is what let the two-phase bugs be found in a selftest
 * rather than on a board.
 *
 * ONE QUESTION DELIBERATELY LEFT AS IT WAS. When an exchange completes and
 * the protocol layer has not yet finished building the next superframe, this
 * arms THE SAME BUFFER AGAIN - identical behavior to x8h7_phase, so that
 * moving to one phase changes one thing only. That means the previous
 * superframe is clocked a second time, and a receiver that does not
 * de-duplicate would act on it twice. The alternative is to arm a
 * permanently-empty superframe, which the protocol allows: a side with
 * nothing to say still clocks the other side's bytes. Worth doing, and worth
 * doing as its own change with its own measurement.
 */

#ifndef X8H7_XCHG_H
#define X8H7_XCHG_H

#include <stdint.h>

#include "x8h7.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * THE LENGTH IN FORCE AT BOOT, and only at boot.
 *
 * It is no longer what anything arms. `arm_active` uses the runtime
 * `exchange_words` below, so this is the value that is in force until
 * something commands another - which makes it the one constant that must
 * equal the driver's own default, because at boot neither end has anything
 * to fall back FROM. tools/linkpair.py asserts that pairing; nothing else
 * does, the two living in different trees.
 *
 * Both sides must still agree at every instant: this side arms a transfer for
 * exactly the length in force and the driver clocks exactly the length in
 * force, and a disagreement moves bytes that mean nothing in both directions.
 * That failure has already cost this project a day.
 */
/*
 * COUNTED IN WORDS, NOT BYTES, AND THE COMPILER IS WHAT SETTLED IT.
 *
 * These were byte counts in a `uint16_t`. Raising the ceiling to 65536 - a
 * power of two for the first time, because moving the check field inside the
 * transfer made it reachable - put the largest legal length one past what
 * that type holds, and the build said so: "conversion from unsigned int to
 * uint16_t changes value from 65536 to 0". A length field that silently
 * reads zero at the maximum is the worst available failure.
 *
 * So the unit is a word. 65536 bytes is 16384 words, which fits with room to
 * spare, and the transferred length is a multiple of 32 words anyway - see
 * X8H7_BURST_WORDS - so nothing expressible is lost.
 *
 * WHICH OF THE THREE LENGTHS THIS IS: the transferred one, what both
 * memory-access engines are programmed with and what is clocked on the wire.
 * The armed count is one word less, because the check occupies the last
 * word; the payload region is one less again, for the header. See "THE THREE
 * LENGTHS" in x8h7.h, which is where they are derived from one another.
 */
#define X8H7X_EXCHANGE_WORDS (X8H7_DEFAULT_SUPERFRAME / X8H7_WORD_BYTES)

/*
 * THE LARGEST EXCHANGE THIS BUILD CAN BE ASKED FOR, and therefore the size of
 * the OUTGOING buffers. Two are reserved, so this costs twice itself in
 * non-cached memory, permanently, whatever size is in force.
 *
 * Taken from the wire format's own ceiling rather than restated here, so the
 * buffers cannot be sized for one bound while the parser enforces another.
 *
 * THE INCOMING SIDE NO LONGER WORKS THIS WAY. It used to reserve two more of
 * these, which is where the "four, two each direction" this comment described
 * came from. The receive side is now a ring whose slots are carved at the
 * length in force rather than at this ceiling, so its memory is a fixed arena
 * and its DEPTH is what varies - see X8H7X_RX_DEPTH_WANT below. Lowering this
 * constant now costs only the top of the negotiable range and the outgoing
 * pair; the bound check in `x8h7x_set_exchange` becomes REACHABLE when it
 * does. At the present value that check is compiled, because 65532 is below
 * what a 16-bit argument can hold, but it can never fire: the only larger
 * values are 65533, 65534 and 65535, and each fails the multiple-of-four test
 * before the bound is reached.
 */
#define X8H7X_EXCHANGE_MAX_WORDS   (X8H7_MAX_SUPERFRAME / X8H7_WORD_BYTES)

/*
 * ==========================================================================
 * THE RECEIVE RING, which is here because two buffers were not depth.
 * ==========================================================================
 *
 * WHAT TWO BUFFERS COULD NOT DO. One set is being filled by the engine while
 * the other holds a completed exchange, and the handoff to the thread was one
 * deep - so the thread could be at most ONE exchange behind. A second
 * completion before the thread took the first overwrote it, and up to a whole
 * exchange of payload, holding any number of subframes for any peripherals,
 * was never parsed.
 *
 * AND BACK PRESSURE ALONE CANNOT CLOSE IT. The flow-control line stops the
 * controller STARTING an exchange; it cannot retract one already begun. This
 * side learns a slot is occupied at the completion that occupies it, which is
 * the earliest it can know, and by then the controller may already be
 * clocking the next. So the line has to be asserted while there is no free
 * slot for the NEXT completion rather than when the current one arrives, and
 * that needs somewhere for the next completion to go - which is depth.
 *
 * DEPTH IS NOT A SPEED FIX. A faster consumer moves the rate at which this
 * starts losing; it does not remove the loss. NO PACKET IS DROPPED AT ANY
 * CLOCK RATE, and what makes that true is structural: a completion always has
 * a free slot, because the controller is held off before the last one is
 * taken. Depth is what buys the lead that the hold-off needs.
 *
 * WHY THE WANTED DEPTH IS A WANT RATHER THAN THE DEPTH. The slots are carved
 * out of one fixed arena at the length in force, so the number that fits
 * depends on that length: at 1024 bytes there is room for far more than this,
 * and at the 65536-byte ceiling there is room for exactly two, which is where
 * this transport started. The depth achieved is reported rather than assumed,
 * because a reader who derives it from this constant would be wrong at every
 * length where the arena binds first.
 *
 * TWO IS THE FLOOR AND IT IS A REAL BOUND, not a formality: at depth one the
 * engine would be re-armed into the slot the thread is parsing, so there is
 * no length this side can serve with less than two.
 */
#define X8H7X_RX_DEPTH_WANT 4u
#define X8H7X_RX_DEPTH_MAX  8u
#define X8H7X_RX_DEPTH_MIN  2u

/*
 * What `x8h7x_exchange_done` reports.
 *
 * X8H7X_NO_SLOT IS UNREACHABLE BY CONSTRUCTION and exists to stay that way.
 * An exchange can only land in a slot the engine was armed into, and the
 * engine is never armed with no slot free - see `park` below. So it is not a
 * drop path: it is the answer no completion can produce, kept so that the
 * line of code which would otherwise overwrite a slot in use cannot be
 * written by accident.
 */
#define X8H7X_SHORT   0
#define X8H7X_TAKEN   1
#define X8H7X_NO_SLOT 2

/*
 * WHERE BOTH SIDES GO WHEN THEY LOSE EACH OTHER, and why it is a constant
 * rather than the last agreed value.
 *
 * A size change cannot be handshaked. The peripheral must be armed at exactly
 * the length the controller will clock, and it cannot know whether its
 * acknowledgment arrived - so there is no message either side can wait for
 * that makes the switch safe. What makes it safe is that both sides, having
 * lost each other, independently choose the SAME fallback and so meet again.
 * A fallback of "the previous size" would have each side choosing from its own
 * history, which after a lost command is not the same history.
 *
 * 256 is the value every build of both sides has always known.
 */
#define X8H7X_EXCHANGE_FALLBACK (X8H7_FALLBACK_BYTES / X8H7_WORD_BYTES)

/*
 * How many consecutive exchanges may carry nothing valid before this side
 * gives up on the size in force.
 *
 * IT HAS TO EXCEED THE SWITCH WINDOW. A commanded size takes effect here two
 * armings after the thread sees the command, and on the other side when it
 * chooses, so even a successful change costs a short run of mismatched
 * exchanges. A threshold at or below that run would revert every successful
 * negotiation back to the fallback, so every size this side was told to use
 * would last a few exchanges and then be abandoned, and the counters would
 * report a working link that never changes size.
 *
 * WHAT THIS COUNTER CANNOT SEE, and why a second mechanism exists beside it.
 *
 * This peripheral is configured for SOFTWARE slave-select management, so it
 * does not gate shifting on its slave-select input: it shifts on the clock
 * and the exchange ends when the armed frame count has moved. It is a clock
 * counter, not a framer, and it does not resynchronize on a chip-select edge.
 *
 * Two consequences follow, and both were got wrong before they were traced:
 *
 *   A LENGTH MISMATCH DOES NOT NECESSARILY BREAK FRAMING. Armed at four times
 *   what the controller clocks per transfer, this side simply accumulates
 *   four of the controller's transfers into one exchange and completes. Byte
 *   zero of the buffer is then the controller's genuine header, every cycle,
 *   so a header check passes and this counter is reset by a link that is
 *   mis-framed. Only the check field spans the whole exchange and therefore
 *   notices. NEGOTIATION IS SAFE ONLY WITH THE CHECK FIELD ON.
 *
 *   AND THE COUNTER ONLY COUNTS EXCHANGES THAT COMPLETE. When the armed count
 *   is never reached - because the controller stopped clocking - no
 *   completion arrives, the thread is never woken, and nothing here is
 *   called at all. A run of zero is not a healthy link; it can equally be a
 *   link that has stopped. Distinguishing those needs a timeout on the
 *   thread, sampling the peripheral's own remaining-frame count, which is a
 *   separate mechanism and not redundant with this one.
 */
#define X8H7X_IDLE_LIMIT 8u

/*
 * ==========================================================================
 * HOW MANY INVALID EXCHANGES ARE FORGIVEN IMMEDIATELY AFTER A LENGTH CHANGE.
 * ==========================================================================
 *
 * THE PROBLEM THIS SOLVES, measured on hardware 2026-12-04.
 *
 * A length change is two writes to two processors and there is no instant at
 * which both are true. This end is commanded over the link and applies the
 * new length at the next arming; the controller is moved by writing its
 * module parameter. Between the two the link is mismatched, every exchange in
 * the window fails its check, and `x8h7x_note_invalid` is what a failed check
 * calls - so each end reaches `X8H7X_IDLE_LIMIT` and retreats to the
 * fallback, correctly, and because the other has not moved yet. Both ends
 * then sit at the fallback and the commanded length is never established.
 *
 * WHY IT WAS NOT SEEN UNTIL THAT DAY. The flag a failed check sets was read
 * inside a conditional compiled for the 16-bit check field while the 32-bit
 * one was selected, so `note_invalid` was never called for a bad check at
 * all. This end applied a commanded length and sat there indefinitely while
 * the controller caught up, and the negotiation worked for weeks on the
 * strength of a detector that could not fire. Repairing the detector is right
 * and it is what made the window visible.
 *
 * WHY NOT HOLD THE FLOW-CONTROL LINE INSTEAD. That was the first design and
 * it deadlocks: the line tells the controller not to send, and what this end
 * is waiting for is an exchange FROM the controller at the new length. Hold
 * the line until one arrives and none can. `shared/x8h7_xchg.c` records that
 * same deadlock from an earlier attempt to park while waiting for the rings
 * to drain.
 *
 * SO THE WINDOW IS FORGIVEN RATHER THAN PREVENTED. For this many invalid
 * exchanges after a length comes into force, a failure does not count toward
 * the fallback. The first VALID exchange ends the window early, because a
 * valid exchange is proof the controller has followed. If the window runs out
 * with no valid exchange, the ordinary count resumes and the fallback still
 * happens - so a length that genuinely cannot be carried still recovers,
 * which is the property the detector exists for.
 *
 * COUNTED IN EXCHANGES, NOT TIME, because this layer is platform-free
 * standard C with a host selftest and has no clock. The quantity being waited
 * for is the controller's own switch, which `tools/linktable_board.py` makes
 * microseconds by issuing both writes from one process on the board - so
 * anything above a handful is margin. 256 is about thirteen milliseconds of
 * mismatched exchanges at the fallback, which is room for the whole procedure
 * and still a twentieth of a second before a hopeless length gives up.
 *
 * NOTHING INVALID IS DELIVERED DURING THE WINDOW. A failed check already
 * discards its superframe before this is reached; forgiving it changes only
 * whether it counts toward retreating.
 */
#define X8H7X_SETTLE_LIMIT 256u

/*
 * THERE IS NO PAYLOAD-REGION CONSTANT, deliberately, and this note is here so
 * one does not come back.
 *
 * `X8H7X_PAYLOAD_BYTES` used to live here as the exchange less its four-byte
 * header, with a comment saying "THE DECLARED LENGTH IS ALWAYS THIS, never
 * the number of bytes actually built". Both halves stopped being true: the
 * firmware now declares what it built rather than the whole region, and the
 * region itself follows the length in force rather than a constant. It had no
 * users left when it was removed.
 *
 * The region is `x8h7x_exchange_words(x) * 4 - 8`, computed where it
 * is needed - and, in the receive path, from the length the completed exchange
 * was ARMED at rather than the length now in force. Those differ on every
 * size increase, which is precisely the bug a convenient constant would have
 * hidden.
 */

/* What the transport should arm next. The offset is into the active buffers
 * and is always zero for a single-phase exchange; it is kept so the transport
 * does not have to care which state machine it is driving. */
/*
 * What to arm the two engines with.
 *
 * TWO BUFFER INDICES, NOT ONE, and the single index this replaced was a
 * defect rather than a simplification.
 *
 * The outgoing set may legitimately stay put: with nothing newly built, the
 * same superframe is clocked again, which the note on `ready` below explains.
 * The incoming set may NOT stay put once its contents have been handed to the
 * thread, because the thread is reading the buffer the next transfer would
 * fill. One index made the outgoing decision govern both, so an exchange that
 * found nothing new to send re-armed the receive engine into the buffer the
 * thread had just been given.
 */
struct x8h7x_arm {
	/*
	 * BOTH FIELDS CARRY THEIR UNIT IN THEIR NAME, and the second one is
	 * why.
	 *
	 * `len_words` was `len`, and the transport used it for two things that
	 * are counted differently: the peripheral's transfer-size register,
	 * which counts data frames and so counts WORDS at a 32-bit width, and
	 * the memory-access engine's reload, whose size argument is in BYTES.
	 * Both took the same 63 at the fallback. The register was right; the
	 * engines moved a quarter of the data, underran at once, and the
	 * exchange never completed - so the coprocessor clocked nothing, the
	 * controller received 252 zero bytes, and the only sign was a check
	 * field of 00000000 against a value that turned out to be exactly the
	 * check of an all-zero buffer.
	 *
	 * The rename is the guard. Four earlier sites of this same class were
	 * found by renaming an accessor so the linker had to name every
	 * caller; this one is a STRUCT FIELD, so no link step could name it
	 * and it survived that pass. Renaming the field is what makes the
	 * compiler walk the uses.
	 */
	uint16_t offset;	/* bytes into the slot */
	uint16_t len_words;	/* data frames, which are words at 32 bits */
	uint8_t tx_buf;
	uint8_t rx_buf;
	/*
	 * ARM NOTHING. The ring has no free slot, so the engine must be left
	 * idle until the consumer frees one.
	 *
	 * THIS IS WHAT MAKES "NO PACKET IS DROPPED" STRUCTURAL RATHER THAN
	 * MEASURED. The alternative was to arm anyway and decide at the next
	 * completion what to do with bytes that had nowhere to go - which is
	 * taking data in and then discarding it, however carefully the
	 * discard is counted. An unarmed engine takes nothing in: the
	 * controller is held off, it waits without a bound, and the exchange
	 * does not happen until this side is ready for it.
	 *
	 * IT CANNOT WEDGE THE LINK, because the only thing that parks the
	 * engine is the consumer being behind and the only thing the consumer
	 * does is catch up: it frees a slot at the end of every pass and arms
	 * the engine there and then. A parked engine therefore lasts from one
	 * completion to the end of the pass servicing it.
	 */
	uint8_t park;
};

struct x8h7x_stats {
	uint32_t exchanges;        /* a full-length exchange completed */
	/*
	 * An exchange completed carrying a length other than the one now in
	 * force. NOT a slave-select edge: this peripheral does not gate
	 * shifting on that input, so nothing here can see one. What drives it
	 * is the armed length and the length in force diverging, which is
	 * what a size change on one end alone produces - measured at 182,
	 * alongside 182 check errors, on 2026-12-01.
	 */
	uint32_t short_exchanges;
	/*
	 * Exchanges that went out carrying an EMPTY superframe, because the
	 * producer had nothing built when the exchange was armed.
	 *
	 * IT USED TO COUNT SOMETHING ELSE AND CALL IT HARMLESS. As `overruns`
	 * it counted exchanges where the previous superframe was clocked a
	 * second time, and its own comment said that was "harmless and
	 * expected on an idle link". It was not harmless: the far end cannot
	 * tell a repeat from a fresh superframe, so every subframe in it was
	 * delivered twice. Now a freed slot declares zero payload, so the
	 * same situation sends nothing instead of sending it again, and this
	 * is the count of the wire time that cost.
	 *
	 * Captures from before 2026-12-02 read against the old meaning:
	 * 58140 of 92135 on the morning of 2026-12-01, when the coprocessor
	 * ran at 64 MHz and the thread could not keep up, every one of which
	 * was also a duplicate delivery. After the core went to 480 MHz it
	 * fell to 1 in 5785 - which is the measurement that made it look
	 * harmless, because a fast enough processor hides it rather than
	 * fixing it.
	 */
	uint32_t tx_empty;
	/*
	 * The most outgoing slots ever built and waiting at once, which is the
	 * transmit twin of `rx_high` and is read the same way: at 1 the
	 * producer never got ahead and the depth is idle, and at `tx_depth`
	 * the producer is limited by the wire rather than by itself.
	 */
	uint8_t tx_high;
	uint32_t sizes_taken;      /* commanded sizes accepted and put in force */
	uint32_t sizes_refused;    /* commanded sizes outside what this build allows */
	uint32_t reverts;          /* times the idle run drove us to the fallback */
	/*
	 * THE LONGEST RUN OF CONSECUTIVE INVALID EXCHANGES THIS LENGTH HAS
	 * SEEN, which is the number `reverts` cannot give on its own.
	 *
	 * A revert needs X8H7X_IDLE_LIMIT consecutive failures, so a length
	 * that fails constantly and a length that fails in bursts of one both
	 * read as zero reverts - and on 2026-12-05 the second was mistaken
	 * for the first. This says how close the detector came: a maximum of
	 * one says the failures are isolated and the length is working
	 * between them, and a maximum just under the limit says the detector
	 * is being missed rather than not triggered.
	 *
	 * Reset with the run itself when the fallback is taken, so it
	 * describes the length currently in force rather than the worst run
	 * since boot.
	 */
	uint32_t idle_run_max;
	/*
	 * Length changes that came into force, and how many invalid exchanges
	 * the settling window forgave across all of them. The second is the
	 * figure that says whether the window is doing anything: zero means
	 * every change was followed before a single exchange failed, and a
	 * number near X8H7X_SETTLE_LIMIT times `settles` means the window is
	 * only just long enough.
	 */
	uint32_t settles;
	uint32_t settle_forgiven;
	/*
	 * THE DROP COUNT IS NOT HERE, because there is no drop path in this
	 * layer for it to count. An exchange with nowhere to go does not
	 * happen: the engine is left unarmed instead, so the bytes never
	 * arrive. The transport keeps one counter on the unreachable return,
	 * where its job is to stay at zero rather than to be read as a rate.
	 */
	/*
	 * The most slots ever in use at once: completed and unparsed, plus the
	 * one the consumer is holding.
	 *
	 * WHAT IT IS FOR. The depth needed is a property of the load, and
	 * nothing in a passing run otherwise says how much of it was used. A
	 * high-water mark that sits at 1 says the consumer never fell behind
	 * and the depth is costing memory for nothing; one that reaches the
	 * depth says the next increment of load is where exchanges start being
	 * held off, which is the warning that arrives before a drop would
	 * have.
	 */
	uint8_t rx_high;
};

struct x8h7x {
	/*
	 * ------------------------------------------------------------------
	 * THE OUTGOING RING, and it is a ring for the same reason the
	 * incoming one is - plus one the incoming one does not have.
	 * ------------------------------------------------------------------
	 *
	 * WHAT TWO BUFFERS AND A FLAG DID. One set was armed and the other
	 * was built into, swapping when the build was declared complete. If a
	 * completion arrived before the producer had finished, there was
	 * nothing new to arm, so THE SAME BUFFER WAS ARMED AGAIN - and its
	 * bytes went out a second time. The far end has no way to tell a
	 * repeat from a fresh superframe: it parses the subframes and hands
	 * them to the peripherals again. On a byte pipe that is duplicated
	 * bytes in the stream. The count for it was called `overruns` and was
	 * documented as "harmless and expected on an idle link".
	 *
	 * SO A FREED SLOT NOW DECLARES ZERO PAYLOAD, which the protocol
	 * allows - a side with nothing to say still clocks the other side's
	 * bytes. Arming it sends an empty superframe instead of a repeat, and
	 * `tx_empty` counts that rather than pretending a duplicate is
	 * nothing.
	 *
	 * THE FOUR FIELDS ARE THE MIRROR OF THE INCOMING RING'S, with the two
	 * parties swapped: there the hardware fills and software consumes,
	 * here software fills and the hardware consumes.
	 *
	 *   tx_fill   the next slot the producer will build into
	 *   tx_send   the oldest built slot not yet armed
	 *   tx_full   how many are built and waiting to be armed
	 *   tx_slot   what is armed NOW, which the engine is reading
	 *
	 * THE ARMED SLOT IS NEVER AVAILABLE TO THE PRODUCER, which is why the
	 * free count is `depth - tx_full - 1` and not `depth - tx_full`. The
	 * engine is reading it, so building into it is the same mistake as
	 * receiving into a slot being parsed - and on this side it would clock
	 * out half a superframe whose header describes the other half.
	 *
	 * The depth is the arena divided at the length in force, exactly as on
	 * the incoming side, and the two are independent numbers because the
	 * two arenas are.
	 *
	 * WHY DEPTH HELPS HERE AT ALL, since something can always be armed:
	 * it is the producer that gains. With one spare slot the producer can
	 * only ever be one superframe ahead, so every exchange it is late for
	 * goes out empty and the payload waits a whole exchange. With depth it
	 * builds ahead, and an exchange finds something to carry even when the
	 * producer was busy. That is the whole of what fills the return
	 * direction.
	 */
	uint8_t tx_slot;
	uint8_t tx_send;
	uint8_t tx_fill;
	uint8_t tx_full;
	uint8_t tx_depth;
	/*
	 * ------------------------------------------------------------------
	 * THE INCOMING RING. Four fields, and each one is a different party's
	 * view of the same slots.
	 * ------------------------------------------------------------------
	 *
	 * `rx_slot` is what the receive engine is armed into, so it is the
	 * slot the NEXT completion will have filled. It advances by one per
	 * exchange handed up, whatever the outgoing side does - which is why
	 * it is a field of its own and not the outgoing index. While one index
	 * served both engines, an exchange with nothing new to send left both
	 * alone and the engine was re-armed into the slot just handed to the
	 * consumer: the hardware writing one end of a buffer while the parser
	 * read the other.
	 *
	 * `rx_take` is the oldest slot the consumer has not taken yet, so the
	 * ring delivers exchanges in the order they arrived.
	 *
	 * `rx_filled` is how many are completed and unclaimed. `rx_parsing` is
	 * 1 while the consumer holds one. THE SUM IS WHAT THE ENGINE MUST NOT
	 * REACH: slots in use are contiguous and end just before `rx_slot`, so
	 * `rx_slot` is free exactly while that sum is below the depth. That
	 * one sentence is the whole safety argument, and every function below
	 * is written to keep it true.
	 *
	 * WHY `rx_parsing` IS COUNTED AS IN USE EVEN THOUGH THE SLOT IS NO
	 * LONGER FILLED. The consumer parses in place rather than copying out,
	 * so the slot is still being read. Dropping it from the count would
	 * make the engine free to be armed into the slot being parsed, which
	 * is the exact hazard depth exists to remove, and the corruption would
	 * arrive after the check field was computed and so be invisible.
	 */
	uint8_t rx_slot;
	uint8_t rx_take;
	uint8_t rx_filled;
	uint8_t rx_parsing;
	/*
	 * How many slots the arena was carved into, which is a property of the
	 * length in force rather than of the build. Set by the transport when
	 * it carves, because the memory is the transport's; bounded here.
	 */
	uint8_t rx_depth;
	/*
	 * THERE IS NO `ready` FLAG ANY MORE. It said "the other set holds a
	 * built superframe", which is a count of one expressed as a boolean -
	 * and with a ring the count is `tx_full` above. A flag could not say
	 * how many were waiting, so it could not tell a producer that was one
	 * ahead from one that was three ahead, and the arming decision it
	 * drove had nothing to fall back on when it was clear except the
	 * buffer that had just been clocked.
	 */
	/*
	 * The length in force, and a length commanded but not yet armed.
	 *
	 * TWO FIELDS RATHER THAN ONE, because a command arrives on the thread
	 * while the interrupt has already armed the next exchange at the old
	 * length. Writing the new length straight into `exchange_words` would
	 * change what the completion handler compares `moved` against while a
	 * transfer of the old length is still in flight, so that transfer
	 * would complete and be counted short. Staging it means the change
	 * lands at an arming boundary, where it is the only thing that moves.
	 *
	 * IN WORDS, AND THE NAME SAYS SO. They were `_bytes` and held bytes;
	 * carrying a word count in a field called bytes is the defect patch
	 * 0011 exists to undo, where one constant served as both a wire bound
	 * and a memory bound and every reader had to guess which. The unit is
	 * in the name so a mixed expression looks wrong where it is written.
	 */
	uint16_t exchange_words;
	uint16_t pending_words;    /* 0 when nothing is staged */
	/*
	 * Armings still to pass before a staged length comes into force.
	 *
	 * WHY THE APPLY IS DELAYED AND NOT IMMEDIATE. The reply to the command
	 * that staged the length is built on the thread, into the buffer that
	 * is not being clocked, and it goes out on the exchange AFTER the one
	 * that carried the command. The arming that swaps to that reply buffer
	 * is the same arming that would otherwise apply the new length - so the
	 * reply would be clocked at the new length, to a controller that is by
	 * the documented procedure still using the old one, and the operator
	 * would never receive the acceptance they were told to wait for.
	 *
	 * One arming of delay puts the reply out at the length the controller
	 * is still clocking, and the change takes effect behind it.
	 */
	uint8_t pending_delay;
	uint16_t idle_run;         /* consecutive exchanges carrying nothing valid */
	/*
	 * Invalid exchanges still to be forgiven after a length change, before
	 * failures count toward the fallback again. Set from
	 * X8H7X_SETTLE_LIMIT when a staged length comes into force, cleared by
	 * the first valid exchange. See that constant for why the window
	 * exists and why it is not a flow-control hold.
	 */
	uint16_t settle_left;
	struct x8h7x_stats stats;
};

/*
 * Start with buffer set 0 armed. The caller must have built a superframe into
 * set 0 first: there is no state in which this side is armed with nothing to
 * send, because the controller may clock an exchange at any moment and a
 * stale buffer would go out.
 */
void x8h7x_init(struct x8h7x *x, struct x8h7x_arm *arm);

/*
 * A slave-select rising edge ended an exchange that moved `moved` bytes.
 *
 * Returns X8H7X_TAKEN if that was a complete exchange AND the ring had a free
 * slot for it, so the caller should publish the slot it just filled and build
 * the next outgoing superframe; X8H7X_NO_SLOT if it completed with nowhere to
 * go, which is counted here and must not be published; X8H7X_SHORT if it was
 * short. In every case `*arm` is filled with what to arm before the next
 * falling edge, so the transport always has something to do.
 *
 * THE SLOT JUST FILLED IS THE CALLER'S `rx_slot` AS IT WAS BEFORE THIS CALL,
 * which is why the transport reads it first. On X8H7X_TAKEN this call has
 * advanced it, so reading it afterwards names the slot the next exchange will
 * fill instead - a one-exchange-late descriptor, which is the kind of mistake
 * that delivers one exchange's length with another's bytes.
 *
 * A SHORT EXCHANGE IS RECOVERED, NOT FATAL. The same buffer is re-armed at
 * offset zero and full length, and the count is what says it happened. The
 * length is taken from the peripheral's own remaining-frame register rather
 * than from what was armed: a transport that trusts the armed length hands
 * truncated data up as a complete superframe, and the protocol layer parses
 * it and acts on it.
 *
 * SAFE TO CALL FROM AN INTERRUPT. It touches only this struct, takes no lock,
 * allocates nothing, and does not look at the received bytes.
 */
int x8h7x_exchange_done(struct x8h7x *x, uint16_t moved, struct x8h7x_arm *arm);

/*
 * ---------------------------------------------------------------- the ring
 *
 * SAFE TO CALL FROM AN INTERRUPT, like everything else here, and the three
 * consumer-side calls must be called with the completion interrupt LOCKED -
 * they mutate the same indices it does. The transport has locked wrappers for
 * exactly this reason: unlocked, a take racing a completion could leave the
 * engine armed into the slot being parsed, which is the one thing the depth
 * exists to prevent.
 */

/*
 * Tell the ring how many slots the transport carved. Returns 1 if it took.
 *
 * REFUSED WHILE ANYTHING IS OUTSTANDING, because this resets the indices and
 * a filled slot's address is about to change underneath it. The transport
 * drains the ring before carving; this refusal is what stops a carve that
 * skipped that step from silently discarding received exchanges.
 *
 * A depth outside X8H7X_RX_DEPTH_MIN..X8H7X_RX_DEPTH_MAX is refused rather
 * than clamped: it means the arena and the length in force disagree about
 * what is possible, and clamping would leave the transport indexing slots the
 * ring does not believe in.
 */
int x8h7x_rx_depth(struct x8h7x *x, uint8_t depth);

/*
 * The same for the outgoing ring, refused on the same terms: nothing built
 * and waiting, and a depth inside the bounds.
 *
 * THE TWO DEPTHS ARE SET SEPARATELY because the two arenas are separate - one
 * is cached and one is not, for reasons measured on this part - and because
 * nothing says a link needs the same slack in both directions. They are
 * reported separately for the same reason.
 */
int x8h7x_tx_depth(struct x8h7x *x, uint8_t depth);

/*
 * 1 while the controller should be held off: there is no free slot for the
 * completion AFTER the one the engine is armed for.
 *
 * IT LEADS BY ONE EXCHANGE, and that is the whole point. Asserting when the
 * last slot is taken would be too late - back pressure cannot retract an
 * exchange the controller has already begun, so the hold-off has to be in
 * force before the slot that exchange will land in is the last one.
 */
int x8h7x_rx_hold(const struct x8h7x *x);

/*
 * Take the oldest completed slot for parsing. Returns 1 and writes the slot
 * number, or 0 if nothing is waiting.
 *
 * The slot stays counted as in use until `x8h7x_rx_release`, because the
 * consumer parses it in place.
 */
int x8h7x_rx_take(struct x8h7x *x, uint8_t *slot);

/* The consumer has finished with the slot it took, so the engine may be
 * armed into it again. */
void x8h7x_rx_release(struct x8h7x *x);

/* Slots neither filled nor being parsed, which is what the engine has left to
 * be armed into. Reported so the depth in use is readable rather than
 * inferred from a hold-off that may never have fired. */
uint8_t x8h7x_rx_free(const struct x8h7x *x);

/* 1 if a completed exchange is waiting to be taken, so the consumer can tell
 * an empty ring from a ring it has not drained - which is what lets it wait
 * for a completion only when there is genuinely nothing to do. */
int x8h7x_rx_pending(const struct x8h7x *x);

/*
 * -------------------------------------------------------- the outgoing ring
 *
 * The producer's two calls, and they are a pair: claim a slot, build into it,
 * declare it built. Until it is declared, a completed exchange will not arm
 * it, so a half-built superframe cannot be clocked.
 *
 * LOCKED AGAINST THE COMPLETION HANDLER, like the incoming side's, because
 * both touch `tx_full`.
 */

/*
 * Claim a free slot to build into. Returns 1 and writes the slot number, or 0
 * when every slot is built and waiting.
 *
 * A ZERO IS BACK PRESSURE, NOT AN ERROR, and the producer's correct response
 * is to build nothing this pass and leave its data queued where it is. The
 * layers above hold it - the frame queues, the acquisition slot - and the
 * next completion frees a slot. Treating it as a failure, or building
 * anyway into a slot that is waiting to be clocked, is the transmit twin of
 * overwriting a received exchange that has not been parsed.
 */
int x8h7x_tx_claim(struct x8h7x *x, uint8_t *slot);

/* The slot claimed above is built and may be clocked. */
void x8h7x_tx_built(struct x8h7x *x);

/* Slots neither built-and-waiting nor armed, so what the producer has left to
 * build into. Reported so the depth in use is readable. */
uint8_t x8h7x_tx_free(const struct x8h7x *x);

/*
 * Command a new exchange length. Returns 1 if it was staged, 0 if refused.
 *
 * REFUSED RATHER THAN CLAMPED. A length this build cannot carry is a
 * disagreement about the protocol, not a number to round into range: clamping
 * would leave the other side clocking what it asked for while this side armed
 * something else, which is the stall both sides exist to avoid. A refusal
 * leaves the length in force untouched, so the link keeps working and the
 * refusal is counted where it can be read.
 *
 * The new length is staged, not applied - see `pending_words`. It comes into
 * force at the next arming.
 */
int x8h7x_set_exchange(struct x8h7x *x, uint16_t n);

/* The length in force now, which is what the other side has to be clocking. */
/*
 * The transferred length in WORDS, and the name says so.
 *
 * IT WAS `x8h7x_exchange_size` AND THAT NEARLY SHIPPED A BROKEN LINK. When
 * the unit changed from bytes to words the fields were renamed but this
 * accessor was not, so not one of its callers had to be re-read - and four
 * of them went on treating the result as bytes. Every one was valid
 * arithmetic, so the firmware compiled and linked clean: the arena was
 * carved a quarter of the size it needed, and the builder was told it had 60
 * bytes of region where it had 248.
 *
 * Renaming it is the guard. A caller that wants bytes now has to say so, and
 * one that was never re-read does not compile at all.
 */
uint16_t x8h7x_exchange_words(const struct x8h7x *x);

/*
 * Told by the layer above whether an exchange that COMPLETED carried
 * something this side could act on.
 *
 * IT SEES ONLY COMPLETED EXCHANGES, which is the limit worth stating here
 * rather than leaving to be discovered. An earlier version of this comment
 * called it "the only thing that can distinguish a working link from a
 * stalled one"; that is false, because a stalled link produces no completion
 * and so never calls either of these. See the note beside X8H7X_IDLE_LIMIT
 * for what covers that case.
 *
 * WHY VALIDITY IS NOT DECIDED HERE. It means a header that checks out and,
 * when the check field is on, a check that passes - neither visible to this
 * file, which sees only how many bytes moved. Under software slave-select
 * management a mismatched length still moves exactly the armed count, so
 * `moved` is always the armed length and can never report a mismatch.
 *
 * `x8h7x_note_invalid` returns 1 if this was the exchange that drove the
 * length back to the fallback, so the caller can record it once rather than
 * polling for a change.
 */
void x8h7x_note_valid(struct x8h7x *x);
int x8h7x_note_invalid(struct x8h7x *x);

/*
 * AN EXCHANGE STOPPED PARTWAY, which is the strongest evidence the two ends
 * disagree about the length: the peripheral was armed for one count and the
 * controller clocked another, so the transfer never finished.
 *
 * It used to go straight to the fallback with no run and no tolerance, on the
 * reasoning that a stopped exchange can mean nothing else. During a length
 * change it means something else: the other end has not followed yet. The two
 * are the same observation with different causes, and the first cannot be
 * distinguished from the second except by knowing a change is in progress.
 *
 * So this forgives a stop while the settling window is open, spending one of
 * it, and retreats to the fallback once the window is closed or spent. A
 * length nothing ever answers at still ends up at the fallback - it just
 * takes the window first.
 *
 * MEASURED 2026-12-04: this path, not the check field, is what reverted every
 * commanded length. 119 stalls in 140 exchanges across one switch, each one
 * retreating immediately, while the window sat open and forgave the 101
 * failures that went through `x8h7x_note_invalid`.
 *
 * Returns 1 if this was the stop that drove the length back to the fallback.
 */
int x8h7x_note_stopped(struct x8h7x *x);

/*
 * Go to the fallback now, without waiting for a run of invalid exchanges to
 * accumulate. Returns 1 if that changed anything.
 *
 * FOR THE CASE THE RUN CANNOT COUNT. The run only advances when an exchange
 * completes, so a link whose exchanges have stopped never reaches the limit -
 * see the note beside X8H7X_IDLE_LIMIT. A caller that has confirmed the
 * peripheral is armed and not progressing has better evidence than the run
 * will ever collect, and calls this instead of waiting for it.
 */
int x8h7x_fallback(struct x8h7x *x);

/*
 * Apply any staged length and fill `*arm`, without an exchange having
 * completed.
 *
 * FOR THE STALL PATH ONLY. Every other arming comes from
 * `x8h7x_exchange_done`, which runs after the last clock of an exchange and
 * therefore cannot tear down a transfer that is still moving. This one has no
 * such guarantee: the caller is asserting that it has confirmed the
 * peripheral is not progressing. Calling it while frames are still moving
 * reintroduces the defect that caught three of four header bytes on hardware
 * and then waited forever.
 */
void x8h7x_rearm(struct x8h7x *x, struct x8h7x_arm *arm);

int x8h7x_selftest(void);
extern const char *x8h7x_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* X8H7_XCHG_H */
