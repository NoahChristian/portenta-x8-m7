/*
 * x8h7_phase - the slave side of a TWO-PHASE exchange, as a state machine.
 *
 * SPDX-License-Identifier: MIT
 *
 * UNREFERENCED, AND KEPT ON PURPOSE: the transport uses x8h7_xchg.{c,h}, and
 * this is the published document's two-phase shape, kept compiling with a
 * passing selftest in case a future driver revision requires it.
 *
 *     CS falls -> 4 header bytes   -> CS rises
 *     CS falls -> N payload bytes  -> CS rises
 *
 * The peripheral must be armed for the right offset and length before each
 * falling edge. EVERY PHASE STARTS AT A KNOWN OFFSET, so a lost step costs
 * one exchange; THE PAYLOAD LENGTH IS CONSTANT, so the next arm needs nothing
 * from the bytes just received; the buffers are doubled. No hardware here.
 *
 * See docs/notes/shared/x8h7_phase.md, "Why the two-phase machine is kept".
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
