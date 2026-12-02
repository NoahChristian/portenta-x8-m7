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
 * `exchange_bytes` below, so this is the value that is in force until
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
#define X8H7X_EXCHANGE_BYTES X8H7_DEFAULT_SUPERFRAME

/*
 * THE LARGEST EXCHANGE THIS BUILD CAN BE ASKED FOR, and therefore the size of
 * the buffers. Four are reserved - two each direction - so this costs four
 * times itself in non-cached memory, permanently, whatever size is in force.
 *
 * Taken from the wire format's own ceiling rather than restated here, so the
 * buffers cannot be sized for one bound while the parser enforces another.
 *
 * On this coprocessor that reserves about 256 KB of the 512 KB the core has,
 * against roughly 22 KB used by everything else. Lowering it is one line and
 * costs only the top of the range - and the bound check in
 * `x8h7x_set_exchange` becomes REACHABLE when it does. At the present value
 * that check is compiled, because 65532 is below what a 16-bit argument can
 * hold, but it can never fire: the only larger values are 65533, 65534 and
 * 65535, and each fails the multiple-of-four test before the bound is
 * reached.
 */
#define X8H7X_EXCHANGE_MAX   X8H7_MAX_SUPERFRAME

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
#define X8H7X_EXCHANGE_FALLBACK 256u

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
 * The region is `x8h7x_exchange_size(x) - X8H7_HDR_BYTES`, computed where it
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
	uint16_t offset;
	uint16_t len;
	uint8_t tx_buf;
	uint8_t rx_buf;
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
	 * Exchanges that completed with nothing newly built to send, so the
	 * previous outgoing superframe was clocked a second time.
	 *
	 * WHAT THIS NUMBER STOPPED MEANING ON 2026-12-01. It used to mark two
	 * things at once, because one index served both engines: no new
	 * superframe to send, AND the receive engine re-armed into the buffer
	 * just handed to the thread. The second is gone - the incoming set
	 * now flips on every handed-up exchange - so this counts only the
	 * duplicate send, which is harmless and expected on an idle link.
	 *
	 * Captures from before that date read differently: 58140 of 92135 on
	 * the morning of 2026-12-01, when the coprocessor ran at 64 MHz and
	 * the thread could not keep up, every one of which was also an
	 * exchange received into a buffer being parsed. After the core went
	 * to 480 MHz it fell to 1 in 5785. The hazard was removed structurally
	 * rather than by the processor being fast enough, because the next
	 * tenant - more payload, more processing - makes the thread lag again.
	 */
	uint32_t overruns;
	uint32_t sizes_taken;      /* commanded sizes accepted and put in force */
	uint32_t sizes_refused;    /* commanded sizes outside what this build allows */
	uint32_t reverts;          /* times the idle run drove us to the fallback */
};

struct x8h7x {
	uint8_t active;            /* OUTGOING set currently armed */
	/*
	 * The INCOMING set currently armed, which moves on its own.
	 *
	 * IT FLIPS ON EVERY EXCHANGE THAT IS HANDED UP, whatever the outgoing
	 * side does. That is the whole point of it being a separate field:
	 * once a completed exchange has been handed to the thread, the thread
	 * owns that buffer until it says otherwise, so the next transfer has
	 * to fill the other one.
	 *
	 * TWO BUFFERS ARE ENOUGH ONLY BECAUSE SOMETHING ELSE HOLDS THE
	 * CONTROLLER BACK. Flipping gives the thread one exchange period to
	 * finish reading; the exchange after that would fill the buffer it was
	 * given. What stops it is the one-deep handoff refusing to be
	 * overwritten and the flow-control line asserted while it is occupied,
	 * so the controller waits. That line fails open on a bound, by
	 * decision, so a thread stalled longer than the bound can still be
	 * read from underneath - and `rx_dropped` is what counts it.
	 */
	uint8_t rx_active;
	uint8_t ready;             /* 1 if the other set holds a built superframe */
	/*
	 * The length in force, and a length commanded but not yet armed.
	 *
	 * TWO FIELDS RATHER THAN ONE, because a command arrives on the thread
	 * while the interrupt has already armed the next exchange at the old
	 * length. Writing the new length straight into `exchange_bytes` would
	 * change what the completion handler compares `moved` against while a
	 * transfer of the old length is still in flight, so that transfer
	 * would complete and be counted short. Staging it means the change
	 * lands at an arming boundary, where it is the only thing that moves.
	 */
	uint16_t exchange_bytes;
	uint16_t pending_bytes;    /* 0 when nothing is staged */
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
 * Returns 1 if that was a complete exchange - meaning the caller should hand
 * the received buffer to the protocol layer and build the next outgoing one -
 * and 0 if it was short. Either way `*arm` is filled with what to arm before
 * the next falling edge, so the transport always has something to do.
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
 * The protocol layer has finished building the next outgoing superframe into
 * the set that is not active. Until this is called, a completed exchange
 * re-arms the same buffer rather than clocking a half-built one.
 */
void x8h7x_buffer_ready(struct x8h7x *x);

/* Which buffer set the protocol layer should build into. */
uint8_t x8h7x_build_target(const struct x8h7x *x);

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
 * The new length is staged, not applied - see `pending_bytes`. It comes into
 * force at the next arming.
 */
int x8h7x_set_exchange(struct x8h7x *x, uint16_t n);

/* The length in force now, which is what the other side has to be clocking. */
uint16_t x8h7x_exchange_size(const struct x8h7x *x);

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
