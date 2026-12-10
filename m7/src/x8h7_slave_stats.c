/*
 * The transport's counters, read by the verbs in verbs.c. Split from
 * x8h7_slave.c.
 *
 * SPDX-License-Identifier: MIT
 *
 * See docs/notes/m7/x8h7_slave.md, "Transport design and history".
 */

#include "x8h7_slave_priv.h"

const struct x8h7x_stats *x8h7_xchg_stats(void)
{
	return &xchg.stats;
}

/*
 * Ring the bus thread's doorbell because an answer was queued from outside
 * it. Callable from any context, interrupt handlers included. The thread
 * finds no exchange behind the ring and treats it as a kick: see the take in
 * slave_loop(). A ring absorbed by the semaphore's limit loses nothing,
 * because the thread is already due to wake.
 */
void x8h7_bus_kick(void)
{
	k_sem_give(&exchange_done);
}

uint32_t x8h7_arm_failures(void)
{
	return arm_failures;
}

/* The wire format, as the peripheral is programmed now. */
char x8h7_link_format(void)
{
	return (periph_format == X8H7X_FORMAT_S) ? 'S' : 'P';
}

uint32_t x8h7_format_programmed(void)
{
	return format_programmed_n;
}

uint32_t x8h7_stock_invalid(void)
{
	return stock_invalid_n;
}

uint32_t x8h7_hunt_solicits(void)
{
	return hunt_solicits_n;
}

/* The peripheral's own fault flags, apart rather than lumped. See the
 * declarations for which repair each one points at. */
uint32_t x8h7_spi_spurious(void)
{
	return spi_spurious_n;
}

uint32_t x8h7_spi_ovr(void)
{
	return spi_ovr_n;
}

uint32_t x8h7_spi_udr(void)
{
	return spi_udr_n;
}

/* Resets of the peripheral after an overrun. See `spi_ovr_since_arm`. */
uint32_t x8h7_spi_resets(void)
{
	return spi_resets_n;
}

uint32_t x8h7_spi_fre(void)
{
	return spi_fre_n;
}

uint32_t x8h7_spi_modf(void)
{
	return spi_modf_n;
}

/* What the last short exchange was armed for and what it moved, in words. */
uint16_t x8h7_short_armed_words(void)
{
	return short_armed_words;
}

uint16_t x8h7_short_moved_words(void)
{
	return short_moved_words;
}

/* The first short exchange since boot, which the recovery cannot overwrite.
 * See first_short_armed_words for what the three numbers decide. */
uint16_t x8h7_first_short_armed_words(void)
{
	return first_short_armed_words;
}

uint16_t x8h7_first_short_moved_words(void)
{
	return first_short_moved_words;
}

uint16_t x8h7_first_short_in_force_words(void)
{
	return first_short_in_force_words;
}

/*
 * The failing headers, handed over as the 32-bit words they were read as so
 * one accessor carries all four bytes. Little-endian, so the `size` field is
 * the low half and its check the high half - which is the comparison the
 * reader of this number is making.
 */
uint32_t x8h7_bad_hdr_first(void)
{
	return (uint32_t)bad_hdr_first[0] |
	       ((uint32_t)bad_hdr_first[1] << 8) |
	       ((uint32_t)bad_hdr_first[2] << 16) |
	       ((uint32_t)bad_hdr_first[3] << 24);
}

uint32_t x8h7_bad_hdr_last(void)
{
	return (uint32_t)bad_hdr_last[0] |
	       ((uint32_t)bad_hdr_last[1] << 8) |
	       ((uint32_t)bad_hdr_last[2] << 16) |
	       ((uint32_t)bad_hdr_last[3] << 24);
}

uint16_t x8h7_bad_hdr_first_words(void)
{
	return bad_hdr_first_words;
}

uint16_t x8h7_bad_hdr_last_words(void)
{
	return bad_hdr_last_words;
}

uint32_t x8h7_bad_hdr_count(void)
{
	return bad_hdr_n;
}

/*
 * WHETHER A SHORT EXCHANGE HAS HAPPENED AT ALL, which the three figures
 * above cannot say for themselves.
 *
 * `first_short_moved_words` is 0 before the first short exchange and was
 * also 0 at the first one measured on 2026-12-04 - an exchange armed for 63
 * words that moved none. So the reading and the initial value are the same
 * number, and a reader of that field alone cannot tell a link that has never
 * cut an exchange short from one whose first failure moved nothing. The verb
 * prints the group as a word rather than a number when this returns 0.
 */
int x8h7_short_seen(void)
{
	return first_short_seen ? 1 : 0;
}

/* Exchanges found paused mid-transfer and left alone. See stall_paused_n. */
uint32_t x8h7_stall_paused(void)
{
	return stall_paused_n;
}

/* Builds asked for before any length was in force. One is startup. */
uint32_t x8h7_build_unsized(void)
{
	return build_unsized_n;
}

/*
 * The wedge path's two figures, which are read together or not at all.
 *
 * `frozen` is how often an outstanding count was confirmed stopped across
 * consecutive polls - the repair working. `stranded` is how many of those cut
 * a transfer the controller still held, which is the only case that can cost
 * an exchange and should be zero on a healthy link. `giveups` is how often a
 * frozen run went on long enough to abandon the length.
 *
 * Frozen climbing with the other two at zero is the ordinary cost of a length
 * change. `stranded` climbing is the wedge being broken, and it should be
 * accompanied by one short exchange each.
 */
/*
 * The arming's cost and how much of it was memory stall. Zero everywhere when
 * X8H7_DWT_LSU is 0, which is how a reader tells "not instrumented" from
 * "instrumented and nothing stalled".
 *
 * READ AS DELTAS over one length's traffic. A lifetime total mixes every
 * length the link has carried, and the length is the axis the defect lives
 * on. See X8H7_DWT_LSU for why figures from two different IMAGES may not be
 * compared at all.
 */
void x8h7_dwt_arming(uint32_t *n, uint32_t *cyc_tot, uint32_t *cyc_max,
		     uint32_t *lsu_tot, uint32_t *lsu_max, uint32_t *lsu_sat)
{
#if X8H7_DWT_LSU
	if (n != NULL) {
		*n = dwt_arm_n;
	}
	if (cyc_tot != NULL) {
		*cyc_tot = dwt_arm_cyc_tot;
	}
	if (cyc_max != NULL) {
		*cyc_max = dwt_arm_cyc_max;
	}
	if (lsu_tot != NULL) {
		*lsu_tot = dwt_lsu_tot;
	}
	if (lsu_max != NULL) {
		*lsu_max = dwt_lsu_max;
	}
	if (lsu_sat != NULL) {
		*lsu_sat = dwt_lsu_sat;
	}
#else
	if (n != NULL) {
		*n = 0u;
	}
	if (cyc_tot != NULL) {
		*cyc_tot = 0u;
	}
	if (cyc_max != NULL) {
		*cyc_max = 0u;
	}
	if (lsu_tot != NULL) {
		*lsu_tot = 0u;
	}
	if (lsu_max != NULL) {
		*lsu_max = 0u;
	}
	if (lsu_sat != NULL) {
		*lsu_sat = 0u;
	}
#endif
}

/*
 * Times the wedge limit was reached. Reported by the `dwt` verb rather than
 * by `wire`, which has 133 bytes of its one-frame cap left and has already
 * overflowed once.
 */
uint32_t x8h7_stall_wedges(void)
{
	return stall_wedges_n;
}

/*
 * WHAT THE CLASSIFIER ACTUALLY SEES, published because its premise is in
 * doubt and no counter could show it.
 *
 * `edges` is chip-select RELEASES - physical rising edges on an active-low
 * line - and it was incremented by `nss_rising` and read by NOTHING until
 * 2026-12-05. A counter nothing reads is the defect this tree keeps finding
 * in itself; this one happens to be the single number that says whether the
 * controller releases chip select between transfers at all.
 *
 * `armed` and `remaining` are the last pair the stall classifier sampled. The
 * classifier declares a stop when remaining sits strictly between zero and
 * armed and does not move, and on an idle link at a 32 MHz core it declares
 * them continuously - so either the controller leaves a transfer part-clocked
 * forever, or these registers do not mean what the classifier assumes. The
 * pair is published so that can be read rather than argued.
 */
/*
 * WHETHER THE EDGE COUNT MEANS ANYTHING IN THIS BUILD.
 *
 * `nss_edges_n` is zero when the interrupt that increments it is compiled
 * out, and a counter reading zero because nothing touches it is the false
 * clean this project keeps paying for. So the verb asks here and prints a
 * word rather than a number when the answer is no. See X8H7_NSS_COUNT.
 */
int x8h7_nss_counted(void)
{
	return X8H7_NSS_IRQ ? 1 : 0;
}

void x8h7_stall_seen(uint32_t *edges, uint32_t *armed, uint32_t *remaining)
{
	if (edges != NULL) {
		*edges = nss_edges_n;
	}
	if (armed != NULL) {
		*armed = stall_last_armed;
	}
	if (remaining != NULL) {
		*remaining = stall_last_remaining;
	}
}

void x8h7_stall_wedge(uint32_t *frozen, uint32_t *stranded, uint32_t *giveups)
{
	if (frozen != NULL) {
		*frozen = stall_frozen_n;
	}
	if (stranded != NULL) {
		*stranded = stall_stranded_n;
	}
	if (giveups != NULL) {
		*giveups = stall_giveups_n;
	}
}

/*
 * Exchanges the peripheral's check field rejected, and how many payloads were
 * dropped as a result. The two are reported separately rather than as one
 * number: they differ when a rejected exchange was also short, and a single
 * figure would hide which of the two happened.
 */
void x8h7_check_counts(uint32_t *errors, uint32_t *dropped)
{
	if (errors != NULL) {
		*errors = check_errors_n;
	}
	if (dropped != NULL) {
		*dropped = check_dropped_n;
	}
}

/* Which check field this image was built with, so the report says what it
 * measured rather than leaving a zero to be read as "no errors". */
int x8h7_check_field(void)
{
	return X8H7_CHECK_FIELD;
}

/* The exchange length in force, which is what the other end has to be
 * clocking. Reported rather than assumed, because a reader that assumes it
 * derives every rate from a length that may not be the one running - which
 * has already produced one wrong measurement on this bench. */
/*
 * THE UNIT BOUNDARY IS HERE, and it is deliberately one place.
 *
 * Inside, the length is a word count: that is what both memory-access
 * engines are programmed with, what the burst arithmetic divides, and what a
 * 16-bit field can still hold now that the ceiling is 65536 bytes.
 *
 * Outside, it is bytes. The controller's module parameter is called
 * `exchange_bytes` and holds bytes, every tool and document on this bench
 * uses that name, and `establish` in tools/linktable.py parses this verb's
 * `exchange_bytes` key to confirm the two ends agree. Renaming a published
 * interface to carry a different unit is the defect patch 0011 exists to
 * undo; keeping the name and the unit together, and converting once, is not.
 *
 * So both are reported, and the names say which is which.
 */
uint16_t x8h7_exchange_words(void)
{
	return x8h7x_exchange_words(&xchg);
}

/*
 * THIS TRUNCATES AT THE CEILING AND THAT IS A KNOWN, OPEN FAULT. At 16384
 * words the length is 65536 BYTES, one past what 16 bits hold, so this returns
 * 0. Widening this return alone is not the fix; the ceiling needs a pass that
 * follows every byte-valued length through both trees.
 *
 * See docs/notes/m7/x8h7_slave.md, "Byte length truncation at the ceiling".
 */
uint32_t x8h7_exchange_bytes(void)
{
	return (uint32_t)x8h7x_exchange_words(&xchg) * X8H7_WORD_BYTES;
}

/*
 * The two counters that say a length disagreement is happening, as opposed to
 * the link merely being noisy.
 *
 * `oversize` is a header declaring more than its exchange carried, which with
 * the check field off is the only evidence of a length mismatch this side can
 * get.
 *
 * `dropped` IS NO LONGER A MEASUREMENT AND IS NOT TO BE READ AS ONE. It used
 * to count completed exchanges whose payload was overwritten before anything
 * parsed it, which was a real path with a real rate - and the receive ring
 * closed it by not arming the engine when there is nowhere to put an
 * exchange, so the bytes are never taken in at all. What is left is a trap on
 * a return no completion can produce. ZERO IS THE ONLY VALUE IT HAS, and a
 * nonzero one is a defect in this transport rather than a busy link.
 *
 * `parked` is the honest figure beside it: times the consumer was the limit
 * and this side stopped being ready, which is back pressure working and costs
 * throughput rather than data.
 */
void x8h7_rx_counts(uint32_t *oversize, uint32_t *dropped, uint32_t *parked)
{
	if (oversize != NULL) {
		*oversize = rx_oversize_n;
	}
	if (dropped != NULL) {
		*dropped = rx_dropped_n;
	}
	if (parked != NULL) {
		*parked = rx_parks_n;
	}
}

/*
 * The outgoing ring, reported in the same shape as the incoming one so the
 * two directions can be read side by side.
 *
 * THE DIRECTIONS ARE NOT INDEPENDENT, which is what these numbers are for.
 * One exchange carries both at once, so whichever side runs out of slots
 * first stops the other: a receive consumer that falls behind parks the
 * engine and then this side cannot send either, and a producer with every
 * slot built waits on the same wire. Reading one direction's figures alone
 * says nothing about which of the two was the limit.
 */
void x8h7_tx_ring(uint32_t *depth, uint32_t *full, uint32_t *free_slots,
		  uint32_t *high, uint32_t *empty, uint32_t *blocked)
{
	if (depth != NULL) {
		*depth = xchg.tx_depth;
	}
	if (full != NULL) {
		*full = xchg.tx_full;
	}
	if (free_slots != NULL) {
		unsigned int key = irq_lock();

		*free_slots = x8h7x_tx_free(&xchg);
		irq_unlock(key);
	}
	if (high != NULL) {
		*high = xchg.stats.tx_high;
	}
	if (empty != NULL) {
		*empty = xchg.stats.tx_empty;
	}
	if (blocked != NULL) {
		*blocked = tx_blocked_n;
	}
}

/*
 * Whether the other core was started by hardware, and whether this build
 * released it.
 *
 * REPORTED BECAUSE THE CONFIGURATION CANNOT SETTLE IT. Zephyr's own
 * initialization releases the other core whenever the BCM4 option byte is
 * set, regardless of CONFIG_STM32H7_BOOT_M4_AT_INIT, which governs only the
 * case where hardware did NOT start it. So "the other core is halted" is a
 * claim about an option byte, and an option byte is not something a build can
 * assert - see the long note in prj.conf.
 */
void x8h7_m4_state(int *bcm4, int *released)
{
	int set;

	/* The mirror reads 0 with the SYSCFG clock off; see m7/src/m4link.c. */
	LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_SYSCFG);
	set = (SYSCFG->UR1 & SYSCFG_UR1_BCM4) ? 1 : 0;

	if (bcm4 != NULL) {
		*bcm4 = set;
	}
	if (released != NULL) {
		/*
		 * Zephyr locks the stop-mode semaphore to release the other
		 * core when BCM4 is set. If it is clear, this build does not
		 * force a boot - CONFIG_STM32H7_BOOT_M4_AT_INIT is off - so
		 * nothing started it.
		 */
		*released = set;
	}
}

/*
 * How the receive ring is divided and how much of it has ever been needed.
 *
 * REPORTED RATHER THAN DERIVED, because a reader cannot compute it. The depth
 * is the arena divided by the length in force and capped by what the ring will
 * use, so it changes when the length does - and anyone working it out from
 * X8H7X_RX_DEPTH_WANT would be wrong at every length where the arena binds
 * first.
 *
 * `high` IS THE ONE TO WATCH. A passing run says nothing about how much of
 * the depth was used; a high-water mark that sits at 1 says the consumer never
 * fell behind, and one that reaches `depth` says the next increment of load is
 * where exchanges start being held off - which is the warning that arrives
 * before a drop would have.
 */
void x8h7_rx_ring(uint32_t *depth, uint32_t *stride, uint32_t *free_slots,
		  uint32_t *high)
{
	if (depth != NULL) {
		*depth = rx_slots;
	}
	if (stride != NULL) {
		*stride = rx_stride;
	}
	if (free_slots != NULL) {
		unsigned int key = irq_lock();

		*free_slots = x8h7x_rx_free(&xchg);
		irq_unlock(key);
	}
	if (high != NULL) {
		*high = xchg.stats.rx_high;
	}
}

/*
 * The arena: the memory RESERVED for the ring, not the memory it uses.
 *
 * It is sized so that the largest negotiable exchange still divides into the
 * minimum depth, so at any shorter length most of it is idle - 4 KB of ring
 * inside 128 KB of reserve at the 1024 bytes this link runs. That is not
 * waste being reported as a figure of merit: it is the price of the exchange
 * length being negotiable at all, and it is exactly what the two
 * ceiling-sized buffers it replaces cost.
 *
 * NOT COMPARABLE TO THE CONTROLLER'S `ui_rx_bytes`, and the report says so
 * where a reader meets both. This is whole exchanges on their way INTO this
 * side's parser; that is payload the controller has already parsed OUT of
 * exchanges and queued for a userspace reader.
 *
 * BOTH ARENAS ARE THIS SIZE and are divided identically, so one figure
 * describes the memory each direction has.
 */
uint32_t x8h7_rx_arena_bytes(void)
{
	return (uint32_t)RX_ARENA_BYTES;
}

/*
 * Confirmed stalls recovered: exchanges that began, stopped part way, and
 * were re-armed at the fallback by the thread rather than by a completion
 * that was never coming.
 *
 * READ IT BESIDE `size_reverts`. A revert with no stall is a length that was
 * wrong and detected by the check field; a stall is a length that was wrong
 * in the direction where nothing completes, which is the case the run of
 * invalid exchanges cannot count.
 */
uint32_t x8h7_stalls(void)
{
	return stalls_n;
}

/*
 * Times the back-pressure line was asserted, and whether it is asserted now.
 *
 * REPORTED BECAUSE NOTHING ELSE OBSERVES IT. The controller's driver ignores
 * this pin today, so without a counter the only observable effect of the
 * mechanism would be the drop count staying at zero - which it already does,
 * for a different reason. This number says the firmware asserted back
 * pressure N times; comparing it against the controller's behavior is what
 * shows whether the other half is listening.
 */
uint32_t x8h7_flow_holdoff(void)
{
	return flow_holdoff_n;
}

/* Re-divisions applied, and the times one was wanted while a ring was busy.
 * Both, for the reason their declarations give: the first alone cannot say
 * whether the mechanism never needed to run or never managed to. */
void x8h7_recarve(uint32_t *applied, uint32_t *deferred)
{
	if (applied != NULL) {
		*applied = recarve_n;
	}
	if (deferred != NULL) {
		*deferred = recarve_deferred_n;
	}
}

int x8h7_flow_held(void)
{
	return (int)flow_held;
}

/*
 * Hold the back-pressure line asserted for a while, on command.
 *
 * THIS EXISTS BECAUSE THE MECHANISM IS OTHERWISE UNTESTABLE FROM OUTSIDE: in
 * normal running the line is asserted far too briefly for the controller ever
 * to find it, so a zero wait count proves nothing. Holding it longer than one
 * transfer interval forces the question.
 *
 * IT DOES NOT TOUCH THE HANDOFF, so no data is at risk while it is held.
 * Bounded at five seconds.
 *
 * See docs/notes/m7/x8h7_slave.md, "The commanded hold".
 */
#define X8H7_FLOW_HOLD_MS_MAX   5000u

/*
 * A TIMER, NOT A POLL IN THE THREAD LOOP. The thread runs when an exchange
 * completes or its stall wait expires, and a held line is what stops exchanges
 * completing, so a release from the thread would wait on the very thing the
 * hold prevents.
 *
 * See docs/notes/m7/x8h7_slave.md, "Releasing a hold on a timer".
 */
static void flow_hold_expired(struct k_timer *t)
{
	ARG_UNUSED(t);

	flow_hold_active = 0u;
	flow_hold_until = 0u;
	/* Only if the handoff is not itself holding the line, or this would
	 * release back pressure that is doing its real job. */
	if (!flow_held) {
		gpio_pin_set_dt(&flow_line, 0);
	}
}

static K_TIMER_DEFINE(flow_hold_timer, flow_hold_expired, NULL);

int x8h7_flow_hold(uint32_t ms)
{
	if (ms > X8H7_FLOW_HOLD_MS_MAX) {
		return 0;
	}

	if (ms == 0u) {
		k_timer_stop(&flow_hold_timer);
		flow_hold_expired(NULL);
		return 1;
	}

	flow_hold_until = k_uptime_get_32() + ms;
	flow_hold_active = 1u;
	flow_holdoff_n++;
	gpio_pin_set_dt(&flow_line, 1);
	k_timer_start(&flow_hold_timer, K_MSEC(ms), K_NO_WAIT);
	return 1;
}

int x8h7_flow_hold_remaining(void)
{
	if (!flow_hold_active) {
		return 0;
	}
	return (int)(flow_hold_until - k_uptime_get_32());
}
