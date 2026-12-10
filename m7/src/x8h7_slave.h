/*
 * The transport's interface to the rest of the image: starting it, ringing
 * it, its counters, and the three calls it makes into main.c.
 *
 * SPDX-License-Identifier: MIT
 *
 * One header, so the compiler checks every caller against the definition.
 * These were declared by hand in each file that used them, which compiles
 * cleanly when a declaration and its definition disagree.
 *
 * See docs/notes/m7/x8h7_slave.md, "Transport design and history".
 */

#ifndef X8H7_SLAVE_H
#define X8H7_SLAVE_H

#include <stddef.h>
#include <stdint.h>

#include "x8h7_xchg.h"

/* ---- provided by main.c, which owns the protocol layers above this one */

size_t x8h7_build_outgoing(uint8_t *buf, size_t cap);
void x8h7_consume_incoming(const uint8_t *payload, uint16_t size);
int x8h7_bus_pending(void);
/* The link has just switched into format P, so anything sent only once in
 * format S - the startup announcement - is due again. */
void x8h7_link_now_project(void);

/* ---- provided by the transport */

/* The wire format: what is armed now ('P' or 'S'), the times the peripheral
 * was reprogrammed for one, format S exchanges whose structure failed, and
 * exchanges the format hunt asked for. See docs/STOCK_STARTUP.md. */
char x8h7_link_format(void);
uint32_t x8h7_format_programmed(void);
uint32_t x8h7_stock_invalid(void);
uint32_t x8h7_hunt_solicits(void);

int x8h7_bus_start(void);
void x8h7_bus_kick(void);

const struct x8h7x_stats *x8h7_xchg_stats(void);
uint32_t x8h7_arm_failures(void);
/* The peripheral's fault flags, counted apart, and the magnitude of the last
 * short exchange. Added 2026-12-04 because the lumped counter behind them was
 * incremented and published nowhere, so a length above the fallback failed
 * with nothing on the link able to say which fault stopped the transfer. */
uint32_t x8h7_spi_spurious(void);
uint32_t x8h7_spi_ovr(void);
uint32_t x8h7_spi_resets(void);
uint32_t x8h7_spi_udr(void);
uint32_t x8h7_spi_fre(void);
uint32_t x8h7_spi_modf(void);
uint16_t x8h7_short_armed_words(void);
uint16_t x8h7_short_moved_words(void);
uint16_t x8h7_first_short_armed_words(void);
uint16_t x8h7_first_short_moved_words(void);
uint16_t x8h7_first_short_in_force_words(void);
uint32_t x8h7_bad_hdr_first(void);
uint32_t x8h7_bad_hdr_last(void);
uint16_t x8h7_bad_hdr_first_words(void);
uint16_t x8h7_bad_hdr_last_words(void);
uint32_t x8h7_bad_hdr_count(void);
int x8h7_short_seen(void);
void x8h7_recarve(uint32_t *applied, uint32_t *deferred);
uint32_t x8h7_stall_paused(void);
uint32_t x8h7_build_unsized(void);
void x8h7_stall_wedge(uint32_t *frozen, uint32_t *stranded,
		      uint32_t *giveups);
void x8h7_dwt_arming(uint32_t *n, uint32_t *cyc_tot, uint32_t *cyc_max,
		     uint32_t *lsu_tot, uint32_t *lsu_max, uint32_t *lsu_sat);
uint32_t x8h7_stall_wedges(void);
void x8h7_stall_seen(uint32_t *edges, uint32_t *armed, uint32_t *remaining);
/* Whether the edge count above is being kept at all - see X8H7_NSS_COUNT. */
int x8h7_nss_counted(void);
void x8h7_check_counts(uint32_t *errors, uint32_t *dropped);
int x8h7_check_field(void);
uint32_t x8h7_exchange_bytes(void);
int x8h7_command_exchange(uint16_t n);
void x8h7_rx_counts(uint32_t *oversize, uint32_t *dropped, uint32_t *parked);
void x8h7_rx_ring(uint32_t *depth, uint32_t *stride, uint32_t *free_slots,
		  uint32_t *high);
void x8h7_tx_ring(uint32_t *depth, uint32_t *full, uint32_t *free_slots,
		  uint32_t *high, uint32_t *empty, uint32_t *blocked);
void x8h7_m4_state(int *bcm4, int *released);
uint32_t x8h7_rx_arena_bytes(void);
uint32_t x8h7_stalls(void);
uint32_t x8h7_flow_holdoff(void);
int x8h7_flow_held(void);
int x8h7_flow_hold(uint32_t ms);
int x8h7_flow_hold_remaining(void);
void x8h7_load_us(uint32_t *isr_us, uint32_t *thread_us);
void x8h7_work_us(uint32_t *iters, uint32_t *consume_us, uint32_t *build_us);

#endif /* X8H7_SLAVE_H */
