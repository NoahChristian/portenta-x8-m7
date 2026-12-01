/*
 * x8h7_phase - the slave side of a TWO-PHASE exchange, as a state machine.
 *
 * SPDX-License-Identifier: MIT
 *
 * UNREFERENCED SINCE 2026-11-29, AND KEPT ON PURPOSE. The transport now uses
 * x8h7_xchg.{c,h}, which does one transfer per exchange instead of two.
 *
 * Why the change: two phases need the peripheral re-armed inside the gap
 * between them, and getting that wrong caught three of four header bytes on
 * hardware and then waited forever. One phase needs one arming per exchange
 * with a whole slave-select assertion of margin. The Linux driver that works
 * on this board also does one transfer per exchange, so one phase is what the
 * other end speaks.
 *
 * THE REASON FIRST GIVEN HERE IS WITHDRAWN. It was that the application
 * processor's bus controller costs about 216 us per transfer "charged per
 * TRANSFER whatever its length", so two phases would pay it four times per
 * read. The cost is per BYTE - about 0.93 us at 25 MHz, with a fixed part
 * near 62 us rather than 216 - so two phases are dearer by about 62 us an
 * exchange, not by 216. See docs/MEASURED.md, 2026-12-01.
 *
 * Why it is still here: two phases are what the published protocol document
 * specifies, so a future driver revision could require them, and rebuilding
 * this machinery would cost more than carrying it. It compiles and its
 * selftest still passes; the build-host harness checks that so it does not
 * rot into something that merely looks available.
 *
 * What it carries that the single-phase version does not need: the per-phase
 * offset arithmetic, the mid-exchange re-arm inside the window the document
 * calls "before the 2nd CS falling edge", and the short-header case. That
 * window is where three of four header bytes were once caught, and not
 * needing it is the largest part of the simplification.
 *
 * WHY THIS IS A SEPARATE FILE. The transport underneath it cannot be tested
 * anywhere but on the board: it is slave-select edges, direct memory access
 * reloads and peripheral registers. The DECISIONS it makes can be tested, and
 * they are the part that was wrong twice. So the decisions live here, with no
 * hardware in them at all, and the register writes live in m7/src and do as
 * little thinking as possible.
 *
 * WHAT IT MODELS. The controller sends one exchange as two slave-select
 * phases:
 *
 *     CS falls -> 4 header bytes   -> CS rises
 *     CS falls -> N payload bytes  -> CS rises
 *
 * This side has to have the peripheral armed for the right buffer offset and
 * length before each of those falling edges. The protocol document is explicit
 * that the window is the gap before the second one.
 *
 * THE TWO THINGS THAT MAKE IT SURVIVABLE
 *
 * 1. EVERY PHASE STARTS AT A KNOWN OFFSET. A previous design armed one long
 *    transfer across both phases, which removed the window - and could never
 *    recover from losing step, because a long transfer has no notion of phase.
 *    One missed exchange desynchronized it permanently. Arming per phase costs
 *    the window back and bounds the damage to a single exchange.
 *
 * 2. THE PAYLOAD LENGTH IS CONSTANT. The controller clocks
 *    max(our length, their length), so this side always declares the maximum
 *    and the payload phase is therefore always the same size. That takes the
 *    header parse out of the window: the next arm needs no information from
 *    the bytes just received.
 *
 * AND THE BUFFERS ARE DOUBLED, so the thread that builds the next outgoing
 * superframe never touches the one being clocked. Without that, the gap
 * between an exchange ending and the next beginning would contain a whole
 * protocol build, and the controller does not wait.
 */

#ifndef X8H7_PHASE_H
#define X8H7_PHASE_H

#include <stddef.h>
#include <stdint.h>

#include "x8h7.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The payload phase is always this many bytes - see note 2 above. */
/*
 * TRACKS THE DEFAULT, NOT THE CEILING, and the distinction arrived after this
 * module was retired.
 *
 * X8H7_MAX_SUPERFRAME became the build's absolute maximum when the exchange
 * length was made negotiable, so deriving from it sized this unused module's
 * exchange at 65528 bytes and put its selftest's static buffers there too.
 * Nothing arms either, because nothing links x8h7_phase.c into the firmware -
 * but the test harness does compile it, and a retired module should not be
 * the largest allocation in the binary that tests the live one.
 */
#define X8H7P_PAYLOAD_BYTES (X8H7_DEFAULT_SUPERFRAME - X8H7_HDR_BYTES)

/* Total an exchange moves, header phase plus payload phase. */
#define X8H7P_EXCHANGE_BYTES X8H7_DEFAULT_SUPERFRAME

enum x8h7p_phase {
	X8H7P_HEADER = 0,
	X8H7P_PAYLOAD = 1,
};

/* What the transport should arm next. Offsets are into the active buffers. */
struct x8h7p_arm {
	uint16_t offset;
	uint16_t len;
	uint8_t buf;     /* which of the two buffer sets to clock */
};

struct x8h7p_stats {
	uint32_t exchanges;      /* both phases completed in order */
	uint32_t resyncs;        /* a phase ended at an unexpected length */
	uint32_t short_header;   /* header phase ended before 4 bytes */
	uint32_t short_payload;  /* payload phase ended early */
	uint32_t overruns;       /* an exchange completed with no free buffer */
};

struct x8h7p {
	enum x8h7p_phase phase;
	uint8_t active;          /* buffer set currently being clocked */
	uint8_t ready;           /* 1 if the other set holds a built superframe */
	struct x8h7p_stats stats;
};

/*
 * Start in the header phase with buffer set 0 armed. The caller must have
 * built a superframe into set 0 first; there is no state in which this side
 * is armed without something to send, because the controller may clock the
 * header phase at any moment and a stale buffer would be transmitted.
 */
void x8h7p_init(struct x8h7p *p, struct x8h7p_arm *arm);

/*
 * A slave-select rising edge happened, ending a phase that moved `moved`
 * bytes. Returns 1 if that completed a whole exchange - meaning the caller
 * should hand the received buffer to the protocol layer and build the next
 * outgoing one - and 0 otherwise. Either way `*arm` is filled with what to
 * arm before the next falling edge.
 *
 * SAFE TO CALL FROM AN INTERRUPT. It touches only this struct, takes no lock,
 * allocates nothing and does not parse the received bytes.
 */
int x8h7p_phase_done(struct x8h7p *p, uint16_t moved, struct x8h7p_arm *arm);

/*
 * The protocol layer has finished building the next outgoing superframe into
 * the set that is not active. Until this is called, a completed exchange
 * leaves the same buffer armed again rather than clocking a half-built one.
 */
void x8h7p_buffer_ready(struct x8h7p *p);

/* Which buffer set the protocol layer should build into. */
uint8_t x8h7p_build_target(const struct x8h7p *p);

int x8h7p_selftest(void);
extern const char *x8h7p_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* X8H7_PHASE_H */
