/*
 * What main.c and verbs.c share: the verb table main.c routes through,
 * and the state main.c keeps that the verbs report.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef VERBS_H
#define VERBS_H

#include <zephyr/kernel.h>
#include "acq.h"
#include "linkframe.h"
#include "linkstatus.h"
#include "linkverb.h"
#include "x8h7.h"

/* Defined in verbs.c. */
extern const struct linkv_table verb_table;

/* Defined in main.c. */
extern uint32_t m4_routed;
extern uint32_t m4_refused;
extern struct acq_slot g_slot;
extern struct acq_stats g_acq_stats;
extern struct linkv_counters g_verb_counters;
extern struct x8h7_stats g_bus_stats;
extern struct linkf_rx g_rx;
extern uint32_t g_out_dropped;
extern struct k_spinlock g_out_lock;
extern uint32_t g_fill_bytes;
extern uint64_t g_fill_total;
extern uint64_t feed_cycles;
extern uint64_t verb_cycles;
extern uint32_t feed_bytes;
extern uint32_t feed_frames;
extern struct links_peer g_peer;
extern char g_status_buf[LINKS_MAX_PACKAGE];
extern size_t g_status_len;
extern bool g_status_due;
extern uint32_t g_status_sent;
extern uint32_t g_status_deferred;
extern uint32_t g_status_rx;
extern uint32_t g_rate_bps;
extern uint32_t g_rate_gen;

#endif /* VERBS_H */
