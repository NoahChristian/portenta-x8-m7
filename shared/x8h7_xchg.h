/*
 * x8h7_xchg - the slave side of a SINGLE-PHASE exchange, as a state machine.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHY THIS REPLACES x8h7_phase. That module implements the protocol
 * document's two-phase exchange - four header bytes clocked under one
 * slave-select assertion, then the payload under a second - and re-arms the
 * peripheral in the window between them. This one implements what the Linux
 * driver on this board actually does: ONE transfer of a fixed length per
 * exchange.
 *
 * The reason is measured, not aesthetic. The application processor's bus
 * controller costs about 216 us per transfer on top of the wire time, and
 * that is charged per TRANSFER regardless of its length. Two phases would
 * charge it twice per exchange - four times per request-and-reply read
 * instead of twice. See docs/MEASURED.md, 2026-11-29.
 *
 * It also retires the most delicate code in the tree. Two phases need the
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
 * with N fixed and agreed by both sides in advance. This side must have the
 * peripheral armed before each falling edge, which it cannot predict, so the
 * arming happens as soon as the previous exchange finishes.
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
 * How many bytes one exchange moves. Both sides must agree: the coprocessor
 * arms its transfer for exactly this many and the driver clocks exactly this
 * many, so a disagreement leaves the slave stalled mid-transfer with bytes
 * outstanding and nothing crossing in either direction. That failure has
 * already cost this project a day.
 */
#define X8H7X_EXCHANGE_BYTES X8H7_MAX_SUPERFRAME

/*
 * The payload region, which is the exchange less its four-byte header.
 *
 * THE DECLARED LENGTH IS ALWAYS THIS, never the number of bytes actually
 * built. A fixed declared length is what makes the arming independent of the
 * bytes just received - there is nothing to compute between exchanges. The
 * subframes are self-delimiting, so trailing zeros are simply not subframes
 * and a short superframe costs nothing but wire time it was going to spend
 * anyway.
 */
#define X8H7X_PAYLOAD_BYTES (X8H7X_EXCHANGE_BYTES - X8H7_HDR_BYTES)

/* What the transport should arm next. The offset is into the active buffers
 * and is always zero for a single-phase exchange; it is kept so the transport
 * does not have to care which state machine it is driving. */
struct x8h7x_arm {
	uint16_t offset;
	uint16_t len;
	uint8_t buf;
};

struct x8h7x_stats {
	uint32_t exchanges;        /* a full-length exchange completed */
	uint32_t short_exchanges;  /* slave-select rose before the full length */
	uint32_t overruns;         /* completed with no built buffer to swap to */
};

struct x8h7x {
	uint8_t active;            /* buffer set currently armed */
	uint8_t ready;             /* 1 if the other set holds a built superframe */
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

int x8h7x_selftest(void);
extern const char *x8h7x_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* X8H7_XCHG_H */
