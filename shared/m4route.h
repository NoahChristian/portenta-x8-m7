/*
 * m4route - which verbs belong to the STM32's Cortex-M4.
 *
 * SPDX-License-Identifier: MIT
 *
 * ONE PIPE, TWO SERVERS. The host reaches both STM32 cores through the same
 * byte pipe (identifier 0x0A), and the Cortex-M7 is the end of it. A request
 * whose verb falls in the range below is not answered by the M7: it is
 * passed, whole, across the inter-core channel, and the M4's reply comes back
 * the same way and leaves on the pipe like any other.
 *
 * A RANGE RATHER THAN A FLAG, so that routing needs nothing beyond the verb
 * byte the request already carries, and an old host that never asks for
 * these numbers sees no change at all. The M7's own verbs stay below 0x80;
 * the range is wide enough that neither side has to renumber to grow.
 *
 * The M4's verbs are numbered from the base, so its identity is 0x80 - the
 * same verb as the M7's 0x01, offset into this range.
 *
 * Included by both cores' firmware and by nothing else, so the two cannot
 * disagree about where the line is.
 */

#ifndef M4ROUTE_H
#define M4ROUTE_H

#define M4_VERB_FIRST  0x80u
#define M4_VERB_LAST   0xBFu

#define M4_V_WHOAMI    0x80u
#define M4_V_BLOCK     0x90u
#define M4_V_STATS     0x91u

#define M4_VERB_IS_ROUTED(v) ((v) >= M4_VERB_FIRST && (v) <= M4_VERB_LAST)

/* The inter-core endpoint both cores register, by name. */
#define M4_IPC_ENDPOINT "x8link"

#endif /* M4ROUTE_H */
