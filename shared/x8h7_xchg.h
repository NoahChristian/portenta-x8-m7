/*
 * x8h7_xchg - the slave side of a SINGLE-PHASE exchange, as a state machine.
 *
 * SPDX-License-Identifier: MIT
 *
 * Models one transfer per exchange, as the Linux driver on this board does:
 *
 *     CS falls -> N bytes, full duplex -> CS rises
 *
 * with N agreed by both sides and NEGOTIABLE AT RUNTIME. The peripheral must
 * be armed before each falling edge, so it is re-armed as soon as the
 * previous exchange finishes - on the peripheral's END-OF-TRANSFER interrupt,
 * NEVER the slave-select edge, which fires while the next exchange may
 * already be running. The set being clocked is never the set being built.
 *
 * NO HARDWARE IN HERE: register writes live in m7/src, so every decision can
 * be tested on a host. x8h7_phase.{c,h} is kept, unreferenced.
 *
 * See docs/notes/shared/x8h7_xchg.md, "The single-phase exchange".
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
 * COUNTED IN WORDS, NOT BYTES: the 65536-byte ceiling does not fit a
 * `uint16_t` as bytes and reads zero, where 16384 words fits.
 *
 * WHICH OF THE THREE LENGTHS THIS IS: the transferred one, what both
 * memory-access engines are programmed with and what is clocked on the wire.
 * The armed count is one word less (the check); the payload region one less
 * again (the header). x8h7.h derives the three from one another.
 *
 * See docs/notes/shared/x8h7_xchg.md, "Exchange length counted in words".
 */
#define X8H7X_EXCHANGE_WORDS (X8H7_DEFAULT_SUPERFRAME / X8H7_WORD_BYTES)

/*
 * THE LARGEST EXCHANGE THIS BUILD CAN BE ASKED FOR, and therefore the size of
 * the OUTGOING buffers. Two are reserved, so this costs twice itself in
 * non-cached memory, permanently, whatever size is in force.
 *
 * Taken from the wire format's own ceiling rather than restated here, so the
 * buffers cannot be sized for one bound while the parser enforces another.
 * The incoming side is a ring carved at the length in force instead - see
 * X8H7X_RX_DEPTH_WANT below.
 *
 * See docs/notes/shared/x8h7_xchg.md, "The largest exchange".
 */
#define X8H7X_EXCHANGE_MAX_WORDS   (X8H7_MAX_SUPERFRAME / X8H7_WORD_BYTES)

/*
 * THE RECEIVE RING DEPTHS. The flow-control line cannot retract an exchange
 * already begun, so it is asserted while there is no free slot for the NEXT
 * completion; depth is what gives the next completion somewhere to go. NO
 * PACKET IS DROPPED AT ANY CLOCK RATE, because a completion always has a
 * free slot.
 *
 * The WANT is not the depth: slots are carved from one fixed arena at the
 * length in force, so the depth achieved is reported, not derived from this.
 * TWO IS A REAL FLOOR: at depth one the engine would be re-armed into the
 * slot the thread is parsing.
 *
 * See docs/notes/shared/x8h7_xchg.md, "The receive ring".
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
 * NEGOTIATION IS SAFE ONLY WITH THE CHECK FIELD ON: under software
 * slave-select management a length mismatch can still frame a genuine
 * header. And the counter sees only exchanges that COMPLETE, so a stopped
 * link needs the separate timeout on the thread.
 *
 * See docs/notes/shared/x8h7_xchg.md, "What the idle counter cannot see".
 */
#define X8H7X_IDLE_LIMIT 8u

/*
 * ==========================================================================
 * HOW MANY INVALID EXCHANGES ARE FORGIVEN IMMEDIATELY AFTER A LENGTH CHANGE.
 * ==========================================================================
 *
 * The two ends switch length at different instants, and the mismatched
 * exchanges between must not retreat either end to the fallback. For this
 * many invalid exchanges after a length comes into force a failure does not
 * count; the first VALID exchange closes the window early, and if it runs out
 * the ordinary count resumes, so a hopeless length still recovers. NOT a
 * flow-control hold, which deadlocks: what is awaited is an exchange FROM the
 * controller. Counted in exchanges because this layer has no clock. Nothing
 * invalid is delivered during the window.
 *
 * See docs/notes/shared/x8h7_xchg.md, "The settling window".
 */
#define X8H7X_SETTLE_LIMIT 256u

/*
 * ==========================================================================
 * THE TWO WIRE FORMATS, both at the fallback length.
 * ==========================================================================
 *
 *   P  32-bit words, with the check field in the last word. Every length
 *      above the fallback is negotiated in this format and no other, because
 *      the check field is what makes negotiation safe.
 *   S  the stock driver's format: 8-bit words and no check field. The boot
 *      format, because the stock driver never commands anything.
 *
 * WHY THE FORMAT MAY HUNT WHEN THE LENGTH MAY NOT. Two ends armed for
 * different lengths complete nothing, so neither length can be tested. At
 * the fallback length both formats move the same number of clocks, so every
 * exchange completes in either, and each is judged on live traffic. After
 * X8H7X_IDLE_LIMIT invalid exchanges at the fallback length, the other
 * format is armed.
 *
 * See docs/STOCK_STARTUP.md.
 */
#define X8H7X_FORMAT_P    0u
#define X8H7X_FORMAT_S    1u
#define X8H7X_BOOT_FORMAT X8H7X_FORMAT_S

/* Bytes in one of the peripheral's data frames: a word in format P, a byte
 * in format S. Every count the peripheral reports is in these frames. */
static inline uint8_t x8h7x_frame_bytes(uint8_t format)
{
	return (format == X8H7X_FORMAT_S) ? 1u : (uint8_t)X8H7_WORD_BYTES;
}

/*
 * THERE IS NO PAYLOAD-REGION CONSTANT, deliberately, and this note is here so
 * one does not come back.
 *
 * The region is `x8h7x_exchange_words(x) * 4 - 8`, computed where it is
 * needed - and, in the receive path, from the length the completed exchange
 * was ARMED at rather than the length now in force. Those differ on every
 * size increase.
 *
 * See docs/notes/shared/x8h7_xchg.md, "The removed payload-region constant".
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
	 * BOTH FIELDS CARRY THEIR UNIT IN THEIR NAME. `len_frames` feeds the
	 * transfer-size register, which counts the peripheral's DATA FRAMES:
	 * words in format P and bytes in format S, so the same exchange is 63
	 * in one and 256 in the other. The memory-access engine's reload takes
	 * BYTES, so a caller converts with `x8h7x_frame_bytes(format)`. The
	 * name is the guard: it makes the compiler walk the uses.
	 *
	 * See docs/notes/shared/x8h7_xchg.md, "Units in the arm fields".
	 */
	uint16_t offset;	/* bytes into the slot */
	uint16_t len_frames;	/* data frames, in `format`'s unit */
	uint8_t format;		/* X8H7X_FORMAT_P or X8H7X_FORMAT_S */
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
	 * producer had nothing built when the exchange was armed. A freed slot
	 * declares zero payload, so this is the wire time spent sending
	 * nothing rather than repeating a superframe. Captures from before
	 * 2026-12-02 counted repeats under another name.
	 *
	 * See docs/notes/shared/x8h7_xchg.md, "The empty-superframe count".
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
	 * SEEN, which is the number `reverts` cannot give on its own: it says
	 * how close the detector came to X8H7X_IDLE_LIMIT. Reset with the run
	 * itself when the fallback is taken, so it describes the length
	 * currently in force rather than the worst run since boot.
	 *
	 * See docs/notes/shared/x8h7_xchg.md, "The longest invalid run".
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
	/* Format switches that came into force, each way. Both rising together
	 * without a valid exchange between says neither format works. */
	uint32_t to_stock;
	uint32_t to_project;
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
	 * THE OUTGOING RING, the mirror of the incoming one with the parties
	 * swapped: software fills and the hardware consumes.
	 *
	 *   tx_fill   the next slot the producer will build into
	 *   tx_send   the oldest built slot not yet armed
	 *   tx_full   how many are built and waiting to be armed
	 *   tx_slot   what is armed NOW, which the engine is reading
	 *
	 * THE ARMED SLOT IS NEVER AVAILABLE TO THE PRODUCER, so the free count
	 * is `depth - tx_full - 1`. A freed slot declares zero payload, so a
	 * completion with nothing built sends an empty superframe, never a
	 * repeat.
	 *
	 * See docs/notes/shared/x8h7_xchg.md, "The outgoing ring".
	 */
	uint8_t tx_slot;
	uint8_t tx_send;
	uint8_t tx_fill;
	uint8_t tx_full;
	uint8_t tx_depth;
	/*
	 * THE INCOMING RING. Four fields, each a different party's view:
	 *
	 *   rx_slot     what the receive engine is armed into, so the slot
	 *               the NEXT completion fills; one per exchange handed up,
	 *               independent of the outgoing index
	 *   rx_take     the oldest slot the consumer has not taken yet
	 *   rx_filled   completed and unclaimed
	 *   rx_parsing  1 while the consumer holds one, parsing it in place
	 *
	 * THE SUM rx_filled + rx_parsing IS WHAT THE ENGINE MUST NOT REACH:
	 * slots in use are contiguous and end just before `rx_slot`, so
	 * `rx_slot` is free exactly while that sum is below the depth.
	 *
	 * See docs/notes/shared/x8h7_xchg.md, "The incoming ring's four fields".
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
	/*
	 * The format in force, and one staged for the next arming. Staged for
	 * the same reason a length is: the thread decides, while the
	 * interrupt has already armed the next exchange in the old format.
	 */
	uint8_t format;
	uint8_t pending_format;
	struct x8h7x_stats stats;
};

/*
 * Start with buffer set 0 armed. The caller must have built a superframe into
 * set 0 first: there is no state in which this side is armed with nothing to
 * send, because the controller may clock an exchange at any moment and a
 * stale buffer would go out.
 */
void x8h7x_init(struct x8h7x *x, struct x8h7x_arm *arm);

/* The same, starting in a given format. `x8h7x_init` starts in
 * X8H7X_BOOT_FORMAT; the self-tests start the project-format cases in P. */
void x8h7x_init_as(struct x8h7x *x, struct x8h7x_arm *arm, uint8_t format);

/* The format in force: what the exchange being clocked was armed in. */
uint8_t x8h7x_format(const struct x8h7x *x);

/*
 * The end-of-transfer interrupt ended an exchange whose memory-access engine
 * moved `moved` words, one short of the transferred length.
 *
 * Returns X8H7X_TAKEN if that was a complete exchange AND the ring had a free
 * slot for it, so the caller should publish the slot it just filled and build
 * the next outgoing superframe; X8H7X_NO_SLOT if it completed with nowhere to
 * go, which is counted here and must not be published; X8H7X_SHORT if it was
 * short. In every case `*arm` is filled with what to arm before the next
 * falling edge, so the transport always has something to do.
 *
 * THE SLOT JUST FILLED IS `rx_slot` AS IT WAS BEFORE THIS CALL; read it first.
 * A short exchange is recovered by re-arming, and `moved` must come from the
 * peripheral's remaining-frame register, not the armed length. SAFE TO CALL
 * FROM AN INTERRUPT: no lock, no allocation, no look at the received bytes.
 *
 * See docs/notes/shared/x8h7_xchg.md, "Completing an exchange".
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
 * The transferred length in WORDS, and the name says so: a caller that wants
 * bytes has to say so, and one written for the old byte-counting name does
 * not compile at all.
 *
 * See docs/notes/shared/x8h7_xchg.md, "The accessor rename to words".
 */
uint16_t x8h7x_exchange_words(const struct x8h7x *x);

/*
 * Told by the layer above whether an exchange that COMPLETED carried
 * something this side could act on: a header that checks out and, with the
 * check field on, a check that passes - neither visible to this file.
 *
 * IT SEES ONLY COMPLETED EXCHANGES. A stalled link produces no completion and
 * never calls either of these; see X8H7X_IDLE_LIMIT for what covers that.
 *
 * `x8h7x_note_invalid` returns 1 if this was the exchange that drove the
 * length back to the fallback, so the caller can record it once rather than
 * polling for a change.
 *
 * See docs/notes/shared/x8h7_xchg.md, "Valid and invalid exchanges".
 */
void x8h7x_note_valid(struct x8h7x *x);
int x8h7x_note_invalid(struct x8h7x *x);

/*
 * AN EXCHANGE STOPPED PARTWAY, which is the strongest evidence the two ends
 * disagree about the length: the peripheral was armed for one count and the
 * controller clocked another, so the transfer never finished.
 *
 * During a length change it means only that the other end has not followed
 * yet, so this forgives a stop while the settling window is open, spending
 * one of it, and retreats to the fallback once the window is closed or spent.
 *
 * Returns 1 if this was the stop that drove the length back to the fallback.
 *
 * See docs/notes/shared/x8h7_xchg.md, "A stopped exchange".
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

/* The hunt driven by frame bytes in each format, in x8h7_hunt_selftest.c. */
int x8h7_hunt_selftest(void);
extern const char *x8h7_hunt_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* X8H7_XCHG_H */
