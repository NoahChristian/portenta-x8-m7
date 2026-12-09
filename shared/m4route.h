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
 * A RANGE RATHER THAN A FLAG: routing reads only the verb byte. The M7's
 * own verbs stay below 0x80; the M4's are numbered from the base, so its
 * identity is 0x80. Included by both cores' firmware, so the two cannot
 * disagree about where the line is.
 * See docs/notes/shared/m4route.md, "Why a verb range".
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
