/*
 * The verbs: the requests the application processor sends on the inner
 * frame layer, one handler each, and the table that routes them. Split
 * from main.c, whose counters most of them report.
 *
 * SPDX-License-Identifier: MIT
 *
 * See docs/notes/m7/main.md, "What this image replaces, and what is tested".
 */

#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/sys/printk.h>
#include <soc.h>                /* UID_BASE, the part's unique identifier */
#include <string.h>

#include "acq.h"
#include "bootepoch.h"
#include "coreclock.h"
#include "linkframe.h"
#include "linkstatus.h"
#include "linkverb.h"
#include "adcdual.h"
#include "tenant.h"
#include "m4link.h"
#include "m4route.h"
#include "wdog.h"
#include "periph.h"
#include "whoami_app.h"
#include "x8h7.h"
#include "x8h7_slave.h"
#include "verbs.h"

#define V_BLOCK  0x10u
#define V_STATS  0x11u
#define V_WIRE   0x12u
#define V_EXCH   0x13u
/* What this end does about the application frame's check field: 0 mandatory,
 * 1 optional, 2 ignored. Settable because the field is narrow on this
 * transport - the exchange beneath it already carries a hardware check - so
 * whether a second one is worth its cost is the application's decision.
 */
#define V_CRCPOL 0x14u
/*
 * Hold the back-pressure line asserted for a commanded number of
 * milliseconds, so the controller's half of the mechanism can be seen to
 * fire. In normal running the line is asserted for microseconds between an
 * exchange completing and the thread collecting it, and the controller looks
 * only when it is about to start a transfer - so it has never found the line
 * asserted, and a controller that cannot see the pin at all would look
 * exactly the same from here.
 */
#define V_FLOWHOLD 0x15u
/*
 * What this end would say about itself on the protocol channel, and what it
 * last heard the other end say. A verb for it because the channel's traffic
 * is one subframe per restart: without this the only way to see whether the
 * announcement mechanism works is to watch the wire at the moment it fires.
 */
#define V_PROTO    0x16u

/*
 * THE SIZED RETURN PATH, a measuring instrument and nothing else: a
 * continuous counting pattern on the byte pipe, so many payload bytes per
 * exchange, until it is told zero. A COUNTER AND NOT A CONSTANT: one that
 * steps by one and never restarts proves bytes arrived ONCE, IN ORDER and
 * WITHOUT REPETITION, so a duplicate is a step backwards and a loss is a
 * jump. It cannot wedge the link: it adds payload to exchanges that are
 * happening anyway.
 *
 * See docs/notes/m7/main.md, "The sized return path".
 */
#define V_TXFILL   0x17u

/*
 * The arming's cost in core cycles and in load-store stall cycles, which is
 * the instrument for the 512-byte underruns at a 32 MHz core, and the
 * magnitude of the short exchanges those underruns turn out to be. Its own
 * verb rather than more lines in `wire`, because that reply is one frame and
 * refused whole when it does not fit. See `verb_dwt`.
 *
 * See docs/notes/m7/main.md, "The arming-cost verb".
 */
#define V_DWT      0x18u

/*
 * Command the core clock, and report what the part is actually running at.
 * Its own verb because it is the provenance of every other figure: the rung
 * a measurement was taken at is something the firmware has to say.
 *
 * WITH NO ARGUMENT IT CHANGES NOTHING and reports, so taking the reading
 * cannot perturb the rate it is reading. THE ARGUMENT IS MEGAHERTZ AND
 * `x8h7_coreclock_set` TAKES HERTZ; the conversion is done once, at the call,
 * with both quantities named for their unit.
 *
 * See docs/notes/m7/main.md, "The clock verb".
 */
#define V_CLK      0x19u

/*
 * THE BRIDGED PERIPHERALS' COUNTERS, AND THE M4 CHANNEL'S. Read-only, in the
 * `key value` grammar `wire` uses. One verb for both because both answer the
 * same question - what this firmware is doing on someone else's behalf - and
 * because the M4's state is what explains a routed verb that went unanswered.
 */
#define V_PERIPH   0x1Au

/*
 * THE DUAL-CONVERTER STREAM: ADC1 and ADC2 converting together, sent to the
 * host on the byte pipe as fast as the link carries. `start <code>` with a
 * sampling-time code 0..7, `stop`, or nothing for the counters alone. The
 * reply is always the counters, with `cmd_rc` saying what the command did,
 * so a capture holding the start and stop replies holds the whole run's
 * accounting. See m7/src/adcdual.c.
 */
#define V_ADCDUAL  0x1Bu

/*
 * THE WATCHDOG TEST: `0` stops the bus thread for good, `1` the peripheral
 * thread, 500 ms after the reply, so the watchdog has to reset the part.
 * Refused while the watchdog is not running. See docs/notes/m7/wdog.md.
 */
#define V_WDHANG   0x1Cu
#define WDHANG_DELAY_MS 500u

/* ------------------------------------------------------------------ verbs */

static uint8_t verb_block(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	struct acq_block blk;
	size_t n = 0;

	ARG_UNUSED(ctx);
	ARG_UNUSED(args);

	if (args_len != 0u) {
		return LINKV_S_BAD_ARGS;
	}
	if (!acq_slot_take(&g_slot, &blk)) {
		/* An OK with no payload would be read as a block of zero
		 * samples, which is a measurement nobody made. */
		return LINKV_S_FAILED;
	}
	if (acq_encode(&blk, out, out_cap, &n) != ACQ_OK) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = n;
	return LINKV_S_OK;
}

/*
 * ======================================================================
 * THE PART'S OWN TEMPERATURE, IN MILLIDEGREES, OR A REASON.
 * ======================================================================
 *
 * A NEGATIVE VALUE IS NOT A COLD PART. It says the reading could not be
 * taken, and the two have to be distinguishable: a sensor that reported a
 * plausible number while not working would have that number believed, and a
 * reader would conclude the part is cool when nothing has measured it.
 *
 *   -1  the device never became ready, so the driver or its converter did
 *       not initialize
 *   -2  the sample could not be fetched
 *   -3  the sample could not be converted to a value
 *
 * Read on demand rather than polled. It is wanted beside a measurement, and
 * a background poller would put a converter sequence inside the arming
 * window this transport exists to keep empty.
 */
#define DIE_TEMP_NOT_READY   (-1)
#define DIE_TEMP_NO_FETCH    (-2)
#define DIE_TEMP_NO_VALUE    (-3)

static int32_t die_temp_millidegrees(void)
{
#if DT_HAS_COMPAT_STATUS_OKAY(st_stm32_temp_cal)
	const struct device *dev = DEVICE_DT_GET_ONE(st_stm32_temp_cal);
	struct sensor_value val;

	if (!device_is_ready(dev)) {
		return DIE_TEMP_NOT_READY;
	}
	if (sensor_sample_fetch(dev) != 0) {
		return DIE_TEMP_NO_FETCH;
	}
	if (sensor_channel_get(dev, SENSOR_CHAN_DIE_TEMP, &val) != 0) {
		return DIE_TEMP_NO_VALUE;
	}
	/* val1 is whole degrees, val2 is millionths. */
	return (int32_t)(val.val1 * 1000 + val.val2 / 1000);
#else
	return DIE_TEMP_NOT_READY;
#endif
}

static uint8_t verb_stats(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	int n;

	ARG_UNUSED(ctx);
	ARG_UNUSED(args);
	ARG_UNUSED(args_len);

	n = snprintk((char *)out, out_cap,
	             "blocks %u\nrejected %u\ngap_us %llu\nfilled %u\n"
	             /* `unknown_type` was counted in the frame layer and
	              * reported nowhere, which is how a test came to
	              * difference it and read zero either way. Added
	              * 2026-12-01, with the frames it is a subset of.
	              */
	             "overwritten %u\nframes %u\nunknown_type %u\n"
	             "crc_errors %u\nresyncs %u\n"
	             "superframes %u\nbus_check_errors %u\nbus_malformed %u\n"
	             "requests %u\nout_dropped %u\n"
	             /*
	              * ===========================================================
	              * THE RECOVERY DETECTOR'S WORST RUN, AND THE BYTES THAT FED
	              * IT. HERE BECAUSE `wire` HAS NO ROOM LEFT FOR THEM.
	              * ===========================================================
	              *
	              * `idle_run_max` is what `reverts` cannot say: one means the
	              * link works between failures, seven that the detector is
	              * being missed rather than not provoked. `bad_hdr_first` and
	              * `bad_hdr_last` are four bytes each, little-endian, of a
	              * header that would not parse: `size` low, its check (the
	              * size exclusive-ored with 0x5555) high.
	              *
	              * See docs/notes/m7/main.md, "Recovery detector fields in stats".
	              */
	             "idle_run_max %u\nbad_hdr %u\n"
	             "bad_hdr_first 0x%08x\nbad_hdr_first_words %u\n"
	             "bad_hdr_last 0x%08x\nbad_hdr_last_words %u\n"
	             /* THE WIRE FORMAT, also here for want of room in `wire`:
	              * what is armed now, the switches each way, how often the
	              * peripheral was reprogrammed for one, format S exchanges
	              * that failed the structural test, and exchanges the hunt
	              * asked for. See docs/STOCK_STARTUP.md. */
	             "link_format %c\nto_stock %u\nto_project %u\n"
	             "format_programmed %u\nstock_invalid %u\nhunt_solicits %u\n",
	             (unsigned)g_acq_stats.blocks,
	             (unsigned)g_acq_stats.rejected,
	             (unsigned long long)g_acq_stats.gap_us,
	             (unsigned)g_acq_stats.filled_sets,
	             (unsigned)g_slot.overwritten,
	             (unsigned)g_rx.stats.frames,
	             (unsigned)g_rx.stats.unknown_type,
	             (unsigned)g_rx.stats.crc_errors,
	             (unsigned)g_rx.stats.resyncs,
	             (unsigned)g_bus_stats.superframes,
	             (unsigned)g_bus_stats.check_errors,
	             (unsigned)g_bus_stats.malformed,
	             (unsigned)g_verb_counters.requests,
	             (unsigned)g_out_dropped,
	             (unsigned)x8h7_xchg_stats()->idle_run_max,
	             (unsigned)x8h7_bad_hdr_count(),
	             (unsigned)x8h7_bad_hdr_first(),
	             (unsigned)x8h7_bad_hdr_first_words(),
	             (unsigned)x8h7_bad_hdr_last(),
	             (unsigned)x8h7_bad_hdr_last_words(),
	             x8h7_link_format(),
	             (unsigned)x8h7_xchg_stats()->to_stock,
	             (unsigned)x8h7_xchg_stats()->to_project,
	             (unsigned)x8h7_format_programmed(),
	             (unsigned)x8h7_stock_invalid(),
	             (unsigned)x8h7_hunt_solicits());
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * What the transport did, emitted raw.
 *
 * THESE ARE THE NUMBERS THAT DISTINGUISH THE FAILURE MODES:
 *
 *   exchanges      both phases completed in order. Zero here with a busy
 *                  controller means the arming window is being missed.
 *   tx_empty       an exchange was armed with nothing built, so it carried an
 *                  empty superframe.
 *   arm_failures   the engine refused a reload. This side's fault, not the
 *                  bus's, and it is counted separately for that reason.
 *
 * See docs/notes/m7/main.md, "What the wire verb's fields distinguish".
 */
static uint8_t verb_wire(void *ctx, const uint8_t *args, uint16_t args_len,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
	const struct x8h7x_stats *p = x8h7_xchg_stats();
	uint32_t check_errors = 0;
	uint32_t check_dropped = 0;
	uint32_t exchanges = 0;
	uint32_t rx_oversize = 0;
	uint32_t rx_dropped = 0;
	uint32_t rx_parked = 0;
	uint32_t rx_depth = 0;
	uint32_t rx_stride = 0;
	uint32_t rx_free = 0;
	uint32_t rx_high = 0;
	uint32_t tx_depth = 0;
	uint32_t tx_full = 0;
	uint32_t tx_free = 0;
	uint32_t tx_high = 0;
	uint32_t tx_empty = 0;
	uint32_t tx_blocked = 0;
	int m4_bcm4 = 0;
	int m4_released = 0;
	uint32_t isr_us = 0;
	uint32_t thread_us = 0;
	uint32_t thread_iters = 0;
	uint32_t consume_us = 0;
	uint32_t build_us = 0;
	uint32_t in_force = x8h7_exchange_bytes();
	uint32_t wedge_frozen = 0;
	uint32_t wedge_stranded = 0;
	uint32_t wedge_giveups = 0;
	int n;

	ARG_UNUSED(ctx);
	ARG_UNUSED(args);

	x8h7_stall_wedge(&wedge_frozen, &wedge_stranded, &wedge_giveups);

	if (args_len != 0u) {
		return LINKV_S_BAD_ARGS;
	}

	/*
	 * The field names follow the single-phase machine. `resyncs`,
	 * `short_header` and `short_payload` were reported here while the
	 * exchange had two phases; with one there is one way to come up
	 * short, and reporting three counters that could only ever move
	 * together would be three chances to read a link fault as three
	 * faults.
	 */
	x8h7_check_counts(&check_errors, &check_dropped);
	x8h7_rx_counts(&rx_oversize, &rx_dropped, &rx_parked);
	x8h7_rx_ring(&rx_depth, &rx_stride, &rx_free, &rx_high);
	x8h7_tx_ring(&tx_depth, &tx_full, &tx_free, &tx_high, &tx_empty,
	             &tx_blocked);
	x8h7_m4_state(&m4_bcm4, &m4_released);
	/*
	 * THE LOAD FIGURES ARE RUNNING TOTALS, NOT A PERCENTAGE, and that is
	 * deliberate. A percentage needs a window, and this side has no way to
	 * know which window the reader cares about; totals plus `uptime_ms`
	 * let the reader difference two reports and get the load over exactly
	 * the interval they measured. Reporting a percentage computed here
	 * would be the load since boot, which for a link that has been idle
	 * most of its life is a number nobody asked for.
	 */
	x8h7_load_us(&isr_us, &thread_us);
	x8h7_work_us(&thread_iters, &consume_us, &build_us);
	/*
	 * SAMPLED HERE, BESIDE `thread_iters`, AND NOT IN THE ARGUMENT LIST
	 * BELOW - because the two are a matched pair and the whole point of
	 * them is that they are equal. Read during the format, the later
	 * sample is always the larger on a busy link, which reads as
	 * exchanges nobody serviced.
	 *
	 * See docs/notes/m7/main.md, "Sampling exchanges beside thread_iters".
	 */
	exchanges = p->exchanges;
	n = snprintk((char *)out, out_cap,
	             "exchanges %u\nshort_exchanges %u\ntx_empty %u\n"
	             "arm_failures %u\nexchange_bytes %u\npayload_bytes %u\n"
	             "exchange_max %u\nexchange_fallback %u\n"
	             "sizes_taken %u\nsizes_refused %u\nsize_reverts %u\n"
	             /* THE SETTLING WINDOW, reported because it is the only
	              * way to see whether a length change is landing cleanly
	              * or only just inside the window. `settles` counts the
	              * changes that came into force; `settle_forgiven` counts
	              * the invalid exchanges they cost. Zero forgiven across
	              * many settles means the controller is following before
	              * a single exchange fails. */
	             "settles %u\nsettle_forgiven %u\n"
	             /* `rx_dropped` IS A TRAP, NOT A RATE. No packet is
	              * dropped: with no free slot the receive engine is not
	              * armed, so the exchange does not happen rather than
	              * happening and being discarded. Zero is the only value
	              * this has, and a nonzero one means the peripheral
	              * completed a transfer this side never armed - a defect
	              * here, not a busy link. `rx_parked` below is the figure
	              * that moves when the consumer is the limit. */
	             "rx_oversize %u\nrx_dropped %u\nstalls %u\n"
	             /* THE RECEIVE RING, which is what makes that zero
	              * structural rather than lucky.
	              *
	              * `rx_depth` is slots, `rx_slot_bytes` what each one
	              * spans, and `rx_arena_bytes` the fixed memory they are
	              * carved out of - so the depth can be checked against
	              * the memory that produced it rather than taken on
	              * trust. The depth is the arena divided by the length in
	              * force, so it CHANGES WITH THAT LENGTH and cannot be
	              * derived from any build constant a reader has.
	              *
	              * `rx_high` is the most slots ever in use at once. It is
	              * the field that says whether the depth is doing
	              * anything: at 1 the consumer never fell behind, and at
	              * `rx_depth` the next increment of load is where
	              * exchanges start being held off - which is the warning
	              * that arrives before a drop would have. */
	             /* `rx_parked` is times the engine was left unarmed
	              * because the consumer had not caught up: the link was
	              * paced by this side's consumer, and nothing was lost.
	              *
	              * `rx_ring_bytes` IS WHAT THE RING USES; `rx_arena_bytes`
	              * is what is reserved, sized so the LARGEST negotiable
	              * exchange still divides into two slots. Neither is
	              * comparable to the controller's `ui_rx_bytes`.
	              *
	              * See docs/notes/m7/main.md, "Receive ring fields in wire".
	              */
	             "rx_depth %u\nrx_slot_bytes %u\nrx_free %u\nrx_high %u\n"
	             "rx_parked %u\nrx_ring_bytes %u\nrx_arena_bytes %u\n"
	             /* THE OTHER DIRECTION, in the same shape, because one
	              * exchange carries both at once and whichever side runs
	              * out of slots first stops the other. A report with five
	              * `rx_` fields and no `tx_` ones invites the conclusion
	              * that the link is understood.
	              *
	              * `tx_blocked` is the producer's twin of `rx_parked`:
	              * passes on which every outgoing slot was already built,
	              * so this side was ready to send faster than the wire
	              * would carry it. Nothing is lost - the payload waits a
	              * pass - so it is the signature of a saturated return
	              * direction rather than a fault. */
	             "tx_depth %u\ntx_full %u\ntx_free %u\ntx_high %u\n"
	             "tx_blocked %u\n"
	             /* Whether the other core was started by hardware, and so
	              * whether anything else is executing on this part while
	              * these figures are taken. It cannot be settled by this
	              * build - see prj.conf - so it is reported. */
	             "m4_bcm4 %d\nm4_released %d\n"
	             /* Back pressure: how often this side told the controller it
	              * was not ready, and whether it is saying so now.
	              *
	              * READ THEM AGAINST `rx_parked` AND `rx_high` BELOW, which
	              * are the same mechanism one step further on: the line is
	              * asserted while the ring has one slot left, and the engine
	              * is left unarmed when it has none. A climbing
	              * `flow_holdoff` is this side pacing the link, and it costs
	              * throughput and nothing else - no exchange is taken in
	              * that cannot be parsed. */
	             "flow_holdoff %u\nflow_held %d\n"
	             "declared_cap %u\ncheck_field %d\ncheck_errors %u\n"
	             "check_dropped %u\n"
	             /* THREAD ITERATIONS, against `exchanges` above. The two
	              * are equal when the thread services one exchange per
	              * pass; more iterations than exchanges means the per-pass
	              * cost derived from thread_us is overstated by that
	              * ratio, and fewer means exchanges completed with nobody
	              * reading them. Without this field thread_us/exchanges
	              * cannot be told apart from the exchange period, which
	              * is what it came to equal at a low core clock.
	              *
	              * consume_us and build_us bracket the two places the
	              * work is, so what is left of thread_us is everything
	              * else in the pass rather than an unattributed total.
	              */
	             /* Inside consume_us: the frame layer's feed, and the verb
	              * dispatch nested inside that. The framer's own work is
	              * feed_us minus verb_us, and consume_us minus feed_us is
	              * the superframe walk that reached it.
	              */
	             "thread_iters %u\nconsume_us %u\nbuild_us %u\n"
	             "feed_us %u\nverb_us %u\n"
	             "feed_bytes %u\nfeed_frames %u\n"
	             "isr_us %u\nthread_us %u\nuptime_ms %u\ncpu_hz %u\n"
	             "die_temp_mc %d\n"
	             /* The frame check field's policy on THIS end, with the
	              * two counters only a relaxed policy can move. Reported
	              * so the combination in force across the two ends is
	              * readable rather than assumed from whatever was last
	              * commanded.
	              */
	             "frame_crc %s\nframe_crc_accepted_bad %u\n"
	             "frame_crc_unchecked %u\n"
	             /* Times the framer squeezed its held bytes down to make
	              * room. It replaced a move per frame delivered with a
	              * move per bufferful, and this is the only place that
	              * difference is observable - without it the counter
	              * would be as unreadable as the controller's flow
	              * counters were when they lived on its device
	              * structure. */
	             "frame_compactions %u\nframe_parse_calls %u\n"
	             /*
	              * THE PERIPHERAL'S OWN FAULT FLAGS, apart rather than
	              * lumped, and the magnitude of the last short exchange.
	              *
	              * Every length above the fallback fails its check at the
	              * controller while this end reports the exchange short,
	              * and the counter that said which fault stopped the
	              * transfer was incremented and never published - so the
	              * failure could not be named from the link at all. These
	              * are read-only and cost one line each.
	              */
	             /*
	              * THREE LINES ONLY. This reply is built in one frame and
	              * refused whole with LINKV_S_TOO_BIG when it does not
	              * fit, so only what cannot be inferred stays: `spi_udr`
	              * and `spi_ovr` name which fault stopped a transfer, and
	              * `stall_paused` is the only evidence that a paused
	              * exchange was waited out rather than destroyed.
	              *
	              * See docs/notes/m7/main.md, "Three fault lines in wire".
	              */
	             /*
	              * MEASURED MARGIN: retake it off the wire before adding a
	              * field here rather than quoting a figure, because the
	              * counters grow digits and there is no room for a field.
	              *
	              * See docs/notes/m7/main.md, "The wire reply's measured margin".
	              */
	             "spi_ovr %u\nspi_udr %u\nstall_paused %u\n"
	             "build_unsized %u\n"
	             /*
	              * THE WEDGE PATH, and these two are read together.
	              *
	              * `stall_frozen` climbing with `stall_giveup` at zero is
	              * the repair working: an outstanding count confirmed
	              * stopped across consecutive polls, re-armed, and the
	              * link carried on. Both climbing is a length the other
	              * end is not following to, which ends at the fallback.
	              *
	              * See docs/notes/m7/main.md, "The wedge path's counters".
	              */
	             "stall_frozen %u\nstall_stranded %u\n"
	             /*
	              * ===============================================
	              * THIS REPLY IS WITHIN BYTES OF ITS LIMIT.
	              * ===============================================
	              *
	              * `LINKF_MAX_PAYLOAD` is the cap and the code
	              * below returns `LINKV_S_TOO_BIG` rather than
	              * truncating - so one more counter does not
	              * corrupt the reply, it removes it, and the
	              * primary instrument for every link measurement
	              * stops answering at all. SO NEW COUNTERS GO IN
	              * `stats`, which has most of a kilobyte free.
	              *
	              * See docs/notes/m7/main.md, "New counters go in stats".
	              */
	             "stall_giveup %u\n",
	             (unsigned)exchanges, (unsigned)p->short_exchanges,
	             (unsigned)p->tx_empty, (unsigned)x8h7_arm_failures(),
	             /*
	              * THE LENGTH IN FORCE, read from the transport rather
	              * than from the constant it booted with, and read ONCE
	              * into `in_force` above.
	              *
	              * Reading it per field let the completion handler change
	              * it between two lines of the same report, so a single
	              * capture could disagree with itself about the one number
	              * it exists to pin down - and every rate a reader derives
	              * from it would be wrong by that ratio.
	              */
	             (unsigned)in_force,
	             /* THE REGION, WHICH IS LESS THE CHECK WORD TOO. This read
	              * `in_force - X8H7_HDR_BYTES` and reported 252 at the
	              * 256-byte fallback where the superframe may really use
	              * 248, because the check field moved inside the
	              * transferred length on 2026-12-04. A reported capacity
	              * four bytes above the real one is what a host would size
	              * its writes against. */
	             (unsigned)(in_force - X8H7_HDR_BYTES - X8H7_CHECK_BYTES),
	             /* BYTES, like every other length in this report. These
	              * two were printed out of the word-counted constants and
	              * read 16384 and 64 beside an `exchange_bytes` of 256. */
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_MAX_WORDS
	                        * X8H7_WORD_BYTES),
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_FALLBACK
	                        * X8H7_WORD_BYTES),
	             (unsigned)p->sizes_taken, (unsigned)p->sizes_refused,
	             (unsigned)p->reverts,
	             (unsigned)p->settles, (unsigned)p->settle_forgiven,
	             (unsigned)rx_oversize, (unsigned)rx_dropped,
	             (unsigned)x8h7_stalls(),
	             (unsigned)rx_depth, (unsigned)rx_stride,
	             (unsigned)rx_free, (unsigned)rx_high,
	             (unsigned)rx_parked, (unsigned)(rx_depth * rx_stride),
	             (unsigned)x8h7_rx_arena_bytes(),
	             (unsigned)tx_depth, (unsigned)tx_full, (unsigned)tx_free,
	             (unsigned)tx_high, (unsigned)tx_blocked,
	             m4_bcm4, m4_released,
	             (unsigned)x8h7_flow_holdoff(), x8h7_flow_held(),
	             /*
	              * THE BUILD'S ABSOLUTE CAP, not the payload region. The
	              * field exists because the cap and the region once
	              * disagreed and every frame this side sent was discarded
	              * for it; reporting them as equal by construction retires
	              * the only way to see that again.
	              *
	              * See docs/notes/m7/main.md, "declared_cap is the absolute cap".
	              */
	             (unsigned)X8H7_MAX_DECLARED,
	             x8h7_check_field(),
	             (unsigned)check_errors, (unsigned)check_dropped,
	             (unsigned)thread_iters, (unsigned)consume_us,
	             (unsigned)build_us,
	             (unsigned)k_cyc_to_us_floor64(feed_cycles),
	             (unsigned)k_cyc_to_us_floor64(verb_cycles),
	             (unsigned)feed_bytes, (unsigned)feed_frames,
	             (unsigned)isr_us, (unsigned)thread_us,
	             (unsigned)k_uptime_get(),
	             (unsigned)sys_clock_hw_cycles_per_sec(),
	             (int)die_temp_millidegrees(),
	             linkf_crc_policy_name(linkf_rx_crc_policy(&g_rx)),
	             (unsigned)g_rx.stats.crc_accepted_bad,
	             (unsigned)g_rx.stats.crc_unchecked,
	             (unsigned)g_rx.stats.compactions,
	             (unsigned)g_rx.stats.parse_calls,
	             (unsigned)x8h7_spi_ovr(), (unsigned)x8h7_spi_udr(),
	             (unsigned)x8h7_stall_paused(),
	             (unsigned)x8h7_build_unsized(),
	             (unsigned)wedge_frozen, (unsigned)wedge_stranded,
	             (unsigned)wedge_giveups);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * Command the exchange length. The argument is decimal text, matching the
 * text every other verb here replies in, so it can be driven from a shell
 * without a client that knows a binary layout.
 *
 * THE REPLY IS CLOCKED AT THE OLD LENGTH. The new one is staged and comes
 * into force at the next arming, so the exchange carrying this reply is the
 * one that was already armed when the command arrived. A caller that changes
 * its own length before reading the reply will not receive it.
 *
 * AND THE REPLY IS NOT AN AGREEMENT. It says this side accepted the number
 * and will arm it next; it cannot say the controller is clocking the same
 * number, because nothing that crosses this link can - a reply can be lost
 * after being sent. What recovers a disagreement is the idle run on both
 * sides and the fallback they both know, not this message.
 */
static uint8_t verb_exch(void *ctx, const uint8_t *args, uint16_t args_len,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t want = 0u;
	uint16_t i;
	int digits = 0;
	int ok;
	int n;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			/* Trailing space is ordinary from a shell; a space
			 * between digits is not, and ends the number. */
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want = want * 10u + (uint32_t)(c - '0');
		digits++;
		/*
		 * Bounded while parsing rather than after. A length is at most
		 * five digits, and accumulating an unbounded run of them would
		 * wrap the accumulator and turn a refusal into an accepted
		 * number that is not the one sent.
		 */
		/*
		 * THE CEILING IS 65536 BYTES AND NO LONGER FITS 16 BITS, which
		 * is why this reads against the real bound rather than against
		 * 0xFFFF. The old guard refused the largest length the part can
		 * carry, as a parse error, before anything had a chance to
		 * accept it.
		 */
		if (digits > 5
		    || want > (uint32_t)X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}

	/*
	 * ======================================================================
	 * THE ARGUMENT IS BYTES AND THE CALL TAKES WORDS. CONVERT HERE.
	 * ======================================================================
	 *
	 * This verb is the published interface and it has always been given a
	 * byte count - the controller's own module parameter is named
	 * `exchange_bytes` and the host writes the same number into both. But
	 * `x8h7_command_exchange` counts words. Passing the byte figure
	 * straight into it refused eight of nine lengths and made the ninth a
	 * false pass.
	 *
	 * See docs/notes/m7/main.md, "exch converts bytes to words".
	 */
	if ((want % X8H7_WORD_BYTES) != 0u) {
		/* Refused here rather than truncated by the division below,
		 * which would stage a length the caller never asked for. */
		ok = 0;
	} else {
		ok = x8h7_command_exchange((uint16_t)(want
						      / X8H7_WORD_BYTES));
	}

	n = snprintk((char *)out, out_cap,
	             /* ALL FOUR IN BYTES. `max` and `fallback` were printed
	              * straight out of the word-counted constants beside an
	              * `in_force` in bytes, so this reply read
	              * "in_force 256, max 16384, fallback 64" - three units in
	              * four lines, and a reader sizing a request against that
	              * max would ask for a quarter of what the part can carry.
	              */
	             "%s %u\nin_force %u\nmax %u\nfallback %u\n",
	             ok ? "staged" : "refused", (unsigned)want,
	             (unsigned)x8h7_exchange_bytes(),
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_MAX_WORDS
	                        * X8H7_WORD_BYTES),
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_FALLBACK
	                        * X8H7_WORD_BYTES));
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * BENCH VERBS: crcpol, flowhold and txfill below, and wdhang. Each makes the
 * link or the part misbehave on purpose so a mechanism can be seen to work,
 * and a tenant's production image has no use for any of them.
 * CONFIG_X8_BENCH_VERBS=n leaves them out, so they answer "no such verb"; see
 * m7/Kconfig.
 */
#ifdef CONFIG_X8_BENCH_VERBS
/*
 * Choose what this end does about the application frame's check field.
 *
 * ARGUMENT IS 0, 1 OR 2 - mandatory, optional, ignored - as decimal text,
 * matching every other verb here so it can be driven from a shell.
 *
 * THIS VERB CANNOT TAKE THE LINK DOWN, unlike `exch`. The field is still
 * written on every frame this end sends whatever the policy is, so the two
 * ends' policies are independent and all nine combinations carry data. What
 * changes is only whether THIS end checks what arrives.
 *
 * AND THE REQUEST ITSELF IS CHECKED UNDER THE OLD POLICY, because the frame
 * carrying it was parsed before this ran. A request to stop checking is
 * therefore verified; a request to start checking is not. That asymmetry is
 * in the safe direction and is worth knowing rather than discovering.
 */
/*
 * flowhold <milliseconds>  -  assert the back-pressure line for that long.
 *
 * Zero releases it. The reply goes out before the hold takes effect in any
 * meaningful sense, because the exchange carrying it is already armed - so a
 * caller gets its acknowledgment and then the line stays down for the
 * commanded time.
 */
/*
 * Arm or disarm the return-path generator. The argument is payload bytes per
 * exchange in decimal; zero stops it.
 *
 * BOUNDED BY THE EXCHANGE LENGTH IN FORCE, not by a constant, because asking
 * for more than an exchange can carry is asking for something this cannot do:
 * the builder would add what fits and the rest would be silently absent from
 * the figure the caller thinks it set. Refused instead, with the length in
 * force reported back so the caller can ask again.
 */
static uint8_t verb_txfill(void *ctx, const uint8_t *args, uint16_t args_len,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t want = 0u;
	uint16_t i;
	int digits = 0;
	int n;
	uint32_t in_force = x8h7_exchange_bytes();
	/* Less the header AND the check word, which is the last word inside
	 * the transferred length since 2026-12-04. Filling to the old figure
	 * would write over the check field. */
	uint16_t region = (uint16_t)(in_force - X8H7_HDR_BYTES
				     - X8H7_CHECK_BYTES);
	uint64_t total_now = 0;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want = want * 10u + (uint32_t)(c - '0');
		digits++;
		if (digits > 5 || want > (uint32_t)X8H7_MAX_SUPERFRAME) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}
	if (want > region) {
		return LINKV_S_BAD_ARGS;
	}

	{
		k_spinlock_key_t key = k_spin_lock(&g_out_lock);

		g_fill_bytes = want;
		/* Taken under the lock with it: the builder adds to it from
		 * the same thread but inside its own critical section, and a
		 * 64-bit read torn across an update prints a figure that was
		 * never the total. */
		total_now = g_fill_total;
		/*
		 * THE PATTERN IS NOT RESTARTED HERE. A reader that was already
		 * following it would see the restart as a jump backwards,
		 * which is exactly the signature of a duplicated exchange -
		 * so arming or re-arming would look like the defect this is
		 * meant to detect. The counter runs from boot, and the reader
		 * synchronizes on whatever value it first sees.
		 */
		k_spin_unlock(&g_out_lock, key);
	}

	/*
	 * `fill_total` IS PRINTED AT ITS FULL SIXTY-FOUR BITS. It is the only
	 * measurement of how many bytes this side produced, and the host
	 * reconciles the pattern against it to size a loss; a 32-bit figure
	 * wraps in under an hour of saturated traffic, and the host's
	 * arithmetic cannot tell a wrap from a counter that was reset.
	 *
	 * See docs/notes/m7/main.md, "fill_total at sixty-four bits".
	 */
	n = snprintk((char *)out, out_cap,
	             "fill_bytes %u\nexchange_bytes %u\npayload_bytes %u\n"
	             "fill_total %llu\n",
	             (unsigned)want, (unsigned)in_force, (unsigned)region,
	             (unsigned long long)total_now);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_flowhold(void *ctx, const uint8_t *args, uint16_t args_len,
                             uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t ms = 0u;
	uint16_t i;
	int digits = 0;
	int n;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		ms = ms * 10u + (uint32_t)(c - '0');
		digits++;
		if (digits > 5 || ms > 5000u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}

	if (!x8h7_flow_hold(ms)) {
		return LINKV_S_BAD_ARGS;
	}

	n = snprintk((char *)out, out_cap,
	             "flow_hold_ms %u\nflow_holdoff %u\n",
	             (unsigned)ms, (unsigned)x8h7_flow_holdoff());
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_crcpol(void *ctx, const uint8_t *args, uint16_t args_len,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t want = 0u;
	uint16_t i;
	int digits = 0;
	int ok;
	int n;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want = want * 10u + (uint32_t)(c - '0');
		digits++;
		if (digits > 2 || want > 99u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}

	ok = linkf_rx_set_crc_policy(&g_rx, (enum linkf_crc_policy)want);

	n = snprintk((char *)out, out_cap,
	             "%s %u\nin_force %s\naccepted_bad %u\nunchecked %u\n",
	             ok ? "taken" : "refused", (unsigned)want,
	             linkf_crc_policy_name(linkf_rx_crc_policy(&g_rx)),
	             (unsigned)g_rx.stats.crc_accepted_bad,
	             (unsigned)g_rx.stats.crc_unchecked);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}
#endif /* CONFIG_X8_BENCH_VERBS */

/*
 * A peer field as text, or the word for not having been told.
 *
 * `struct links_peer` carries a presence flag per field because an absent
 * key and a zero are different claims - that distinction is the reason this
 * format exists rather than a packed structure with sentinel values. A
 * report that prints the held zero throws it away at the last step.
 *
 * See docs/notes/m7/main.md, "Unreported peer fields".
 */
static const char *peer_u32(char *buf, size_t cap, int have, uint32_t value)
{
	if (!have) {
		return "unreported";
	}

	(void)snprintk(buf, cap, "%u", (unsigned)value);
	return buf;
}

/*
 * What this end would announce, and what it last heard announced at it.
 *
 * The package itself is echoed line by line under a `pkg` key, rather than
 * described, so that the bytes a reader would receive can be compared with
 * the bytes this end believes it is sending. A description of a format is
 * not evidence about it.
 *
 * The peer fields are read without taking the lock, the same way the other
 * counter verbs here read theirs: the bus thread writes them, so a report
 * can catch one mid-update. For a diagnostic that is the right trade -
 * holding the lock across a reply this long would put the formatting inside
 * the window the transport exists to keep empty.
 */
/*
 * THE ARMING'S COST, IN ITS OWN VERB RATHER THAN IN `wire`.
 *
 * `wire` is built into ONE frame and refused whole with LINKV_S_TOO_BIG when
 * it does not fit, and its counters grow digits. A verb of its own costs one
 * table row and leaves that margin alone.
 *
 * Read as DELTAS across one length's traffic, and never compared against
 * another image: see X8H7_DWT_LSU in x8h7_slave.c for why.
 *
 * See docs/notes/m7/main.md, "The arming-cost verb's reply".
 */
static uint8_t verb_dwt(void *ctx, const uint8_t *args, uint16_t args_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t n = 0;
	uint32_t cyc_tot = 0;
	uint32_t cyc_max = 0;
	uint32_t lsu_tot = 0;
	uint32_t lsu_max = 0;
	uint32_t lsu_sat = 0;
	uint32_t edges = 0;
	uint32_t armed = 0;
	uint32_t remaining = 0;
	int len;

	(void)ctx;
	(void)args;
	(void)args_len;

	x8h7_dwt_arming(&n, &cyc_tot, &cyc_max, &lsu_tot, &lsu_max, &lsu_sat);
	x8h7_stall_seen(&edges, &armed, &remaining);

	/*
	 * `nss_edges` IS PRINTED AS A WORD WHEN IT IS NOT COUNTED.
	 *
	 * The slave-select interrupt that increments it is compiled out by
	 * default, because it arrives once per 32-bit word and ran 196,500
	 * times a second at the fallback length - see X8H7_NSS_COUNT in
	 * m7/src/x8h7_slave.c. A zero here would read as "no edges", which is
	 * the false clean this tree keeps paying for, and the host tools parse
	 * `name value` pairs only when the value is an integer - so a word
	 * makes the field absent to them rather than zero.
	 */
	char b_edges[12];

	if (x8h7_nss_counted()) {
		(void)snprintk(b_edges, sizeof(b_edges), "%u", (unsigned)edges);
	} else {
		(void)snprintk(b_edges, sizeof(b_edges), "off");
	}

	/*
	 * THE SHORT EXCHANGE'S MAGNITUDE, here rather than in `wire` because
	 * that reply has no room for five more lines.
	 *
	 * ALL FIVE PRINT AS A WORD WHEN NOTHING IS SHORT YET, for the reason
	 * x8h7_short_seen states: a short exchange can move ZERO words, which
	 * is also what the field holds before any short exchange. The armed
	 * fields are gated on the same flag rather than on their own value,
	 * so one flag read by all five leaves nothing for a reader to infer.
	 *
	 * See docs/notes/m7/main.md, "Short-exchange fields in dwt".
	 */
	char b_s_armed[12];
	char b_s_moved[12];
	char b_fs_armed[12];
	char b_fs_moved[12];
	char b_fs_force[12];

	if (x8h7_short_seen()) {
		(void)snprintk(b_s_armed, sizeof(b_s_armed), "%u",
		               (unsigned)x8h7_short_armed_words());
		(void)snprintk(b_s_moved, sizeof(b_s_moved), "%u",
		               (unsigned)x8h7_short_moved_words());
		(void)snprintk(b_fs_armed, sizeof(b_fs_armed), "%u",
		               (unsigned)x8h7_first_short_armed_words());
		(void)snprintk(b_fs_moved, sizeof(b_fs_moved), "%u",
		               (unsigned)x8h7_first_short_moved_words());
		(void)snprintk(b_fs_force, sizeof(b_fs_force), "%u",
		               (unsigned)x8h7_first_short_in_force_words());
	} else {
		(void)snprintk(b_s_armed, sizeof(b_s_armed), "none");
		(void)snprintk(b_s_moved, sizeof(b_s_moved), "none");
		(void)snprintk(b_fs_armed, sizeof(b_fs_armed), "none");
		(void)snprintk(b_fs_moved, sizeof(b_fs_moved), "none");
		(void)snprintk(b_fs_force, sizeof(b_fs_force), "none");
	}

	/*
	 * THE ARENA RE-DIVISION, BOTH NUMBERS. `recarve_deferred` climbing
	 * while `recarve_applied` stays put means a ring is never idle at an
	 * arming, so no depth is ever gained - which is what had this
	 * mechanism removed on 2026-12-02.
	 *
	 * Publishing only the applied count would let a reader conclude the
	 * division was already right for the length in force, and go on
	 * attributing the controller's paused transfers to the wire while
	 * back pressure stayed asserted on every exchange.
	 */
	uint32_t recarve_applied = 0;
	uint32_t recarve_deferred = 0;

	x8h7_recarve(&recarve_applied, &recarve_deferred);

	len = snprintk((char *)out, out_cap,
	               "arm_n %u\narm_cyc_tot %u\narm_cyc_max %u\n"
	               "lsu_tot %u\nlsu_max %u\nlsu_sat %u\n"
	               "stall_wedges %u\nnss_edges %s\n"
	               "recarve_applied %u\nrecarve_deferred %u\n"
	               "last_armed %u\nlast_remaining %u\n"
	               "short_armed_words %s\nshort_moved_words %s\n"
	               "first_short_armed_words %s\n"
	               "first_short_moved_words %s\n"
	               "first_short_force_words %s\n"
	               /* Resets of the peripheral after an overrun, here
	                * because `wire` has no room. Climbing with `spi_ovr`
	                * is the recovery running; see `spi_ovr_since_arm`. */
	               "spi_resets %u\n"
	               "cpu_hz %u\n",
	               (unsigned)n, (unsigned)cyc_tot, (unsigned)cyc_max,
	               (unsigned)lsu_tot, (unsigned)lsu_max,
	               (unsigned)lsu_sat,
	               (unsigned)x8h7_stall_wedges(),
	               b_edges,
	               (unsigned)recarve_applied, (unsigned)recarve_deferred,
	               (unsigned)armed, (unsigned)remaining,
	               b_s_armed, b_s_moved,
	               b_fs_armed, b_fs_moved, b_fs_force,
	               (unsigned)x8h7_spi_resets(),
	               (unsigned)sys_clock_hw_cycles_per_sec());
	if (len < 0 || (size_t)len >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)len;
	return LINKV_S_OK;
}

static uint8_t verb_proto(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	char b_epoch[12];
	char b_evalid[12];
	char b_rate[12];
	char b_gen[12];
	char b_max[12];
	char b_now[12];
	size_t used = 0;
	size_t i;
	size_t line;
	int n;

	(void)ctx;
	(void)args;
	(void)args_len;

	n = snprintk((char *)out, out_cap,
	             "epoch %u\nepoch_valid %u\nrate_bps %u\nrate_gen %u\n"
	             "package_bytes %u\nsent %u\ndeferred %u\ndue %u\n"
	             "received %u\npeer_packages %u\npeer_epoch %s\n"
	             "peer_epoch_held %u\npeer_epoch_valid %s\n"
	             "peer_restarts %u\npeer_rate_bps %s\npeer_rate_gen %s\n"
	             "peer_exchange_max %s\npeer_exchange_now %s\n"
	             "peer_crc_policy %s\npeer_unknown_keys %u\n"
	             "peer_malformed %u\n",
	             (unsigned)bootepoch_count(),
	             (unsigned)(bootepoch_kept() ? 1 : 0),
	             (unsigned)g_rate_bps, (unsigned)g_rate_gen,
	             (unsigned)g_status_len, (unsigned)g_status_sent,
	             (unsigned)g_status_deferred,
	             (unsigned)(g_status_due ? 1 : 0),
	             (unsigned)g_status_rx,
	             (unsigned)g_peer.packages,
	             peer_u32(b_epoch, sizeof(b_epoch), g_peer.have_epoch,
	                      g_peer.epoch),
	             (unsigned)g_peer.have_epoch,
	             peer_u32(b_evalid, sizeof(b_evalid),
	                      g_peer.have_epoch_valid, g_peer.epoch_valid),
	             (unsigned)g_peer.epoch_changes,
	             peer_u32(b_rate, sizeof(b_rate), g_peer.have_rate_bps,
	                      g_peer.rate_bps),
	             peer_u32(b_gen, sizeof(b_gen), g_peer.have_rate_gen,
	                      g_peer.rate_gen),
	             peer_u32(b_max, sizeof(b_max), g_peer.have_exchange_max,
	                      g_peer.exchange_max),
	             peer_u32(b_now, sizeof(b_now), g_peer.have_exchange_now,
	                      g_peer.exchange_now),
	             g_peer.have_crc_policy ? g_peer.crc_policy : "unreported",
	             (unsigned)g_peer.unknown_keys,
	             (unsigned)g_peer.malformed);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	used = (size_t)n;

	/* The prepared package, one line at a time. */
	i = 0u;
	while (i < g_status_len) {
		for (line = i; line < g_status_len; line++) {
			if (g_status_buf[line] == '\n') {
				break;
			}
		}
		n = snprintk((char *)out + used, out_cap - used, "pkg %.*s\n",
		             (int)(line - i), &g_status_buf[i]);
		if (n < 0 || (size_t)n >= (out_cap - used)) {
			return LINKV_S_TOO_BIG;
		}
		used += (size_t)n;
		i = line + 1u;
	}

	*out_len = used;
	return LINKV_S_OK;
}

/*
 * WHY THE OUTCOME IS A WORD RATHER THAN A NUMBER. This reply is read by a
 * person at a shell and by `tools/rungs.py`, and three of the five outcomes
 * leave the part at a rate other than the one commanded. A numeric code would
 * put the burden of knowing which is which on every reader; the word says it.
 */
static const char *clk_status_text(int rc)
{
	switch (rc) {
	case X8H7_CLK_OK:          return "ok";
	case X8H7_CLK_UNREACHABLE: return "unreachable";
	case X8H7_CLK_ABOVE_BOOT:  return "above_boot";
	case X8H7_CLK_WAITSTATES:  return "waitstates";
	case X8H7_CLK_PARKED:      return "parked";
	case X8H7_CLK_DIVP_REFUSED: return "divp_refused";
	case X8H7_CLK_LOOP_STUCK:  return "loop_stuck";
	case X8H7_CLK_VOLTAGE:     return "voltage";
	default:                   return "unknown";
	}
}

static uint8_t verb_clk(void *ctx, const uint8_t *args, uint16_t args_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
	struct x8h7_clk_report r;
	struct x8h7_clk_trace t;
	uint32_t want_mhz = 0u;
	uint32_t hold_s = 0u;
	uint16_t i = 0u;
	int digits = 0;
	int hold_digits = 0;
	int rc = X8H7_CLK_OK;
	const char *status = "report";
	int n;

	(void)ctx;

	/*
	 * WITHOUT THE BENCH VERBS, `clk` STILL REPORTS: the rate is the
	 * provenance of every figure. Only commanding a rate is refused.
	 */
	if (!IS_ENABLED(CONFIG_X8_BENCH_VERBS) && args_len > 0u) {
		static const char why[] = "clock changes are a bench verb";

		if (out_cap < sizeof(why) - 1u) {
			return LINKV_S_TOO_BIG;
		}
		memcpy(out, why, sizeof(why) - 1u);
		*out_len = sizeof(why) - 1u;
		return LINKV_S_DENIED;
	}

	/*
	 * `clk keep` HOLDS THE RATE A TRIAL REACHED, and is recognized before
	 * the number parse because it is the one argument that is not one.
	 * Matched on the whole word rather than its first letter, so a
	 * mistyped rate cannot silently cancel a deadline the caller is
	 * relying on to get the part back.
	 */
	if (args_len >= 4u && args[0] == 'k' && args[1] == 'e' &&
	    args[2] == 'e' && args[3] == 'p') {
		status = x8h7_coreclock_keep() ? "kept" : "nothing_to_keep";
		goto report;
	}

	for (; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want_mhz = want_mhz * 10u + (uint32_t)(c - '0');
		digits++;
		/*
		 * Bounded while parsing. The highest rung is 480, so four
		 * digits is already past anything this part can run; letting
		 * the accumulator take an unbounded run of them would wrap it
		 * and turn a refusal into an accepted number that is not the
		 * one sent.
		 */
		if (digits > 4 || want_mhz > 1000u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	/*
	 * A SECOND NUMBER IS THE DEADLINE IN SECONDS, and its absence means no
	 * deadline - so every caller written before this existed keeps the
	 * behavior it was written against.
	 *
	 * BOUNDED AT 300 BECAUSE IT IS A RECOVERY MECHANISM, not a schedule.
	 * The point of it is that a rung which kills the link releases the
	 * part by itself, and a deadline longer than a person waits before
	 * reaching for the debug port has stopped serving that purpose. The
	 * bound also keeps `K_SECONDS` far from overflowing its tick
	 * conversion, which an unbounded value read off the wire would not.
	 */
	for (; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (hold_digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		hold_s = hold_s * 10u + (uint32_t)(c - '0');
		hold_digits++;
		if (hold_digits > 3 || hold_s > 300u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits > 0) {
		/* MEGAHERTZ IN, HERTZ OUT. The one conversion, named. */
		const uint32_t want_hz = want_mhz * 1000000u;

		/*
		 * ONE ENTRY POINT FOR BOTH, with a zero deadline meaning none,
		 * so there is no second copy of the sequence to keep in step.
		 */
		rc = x8h7_coreclock_set_for(want_hz, hold_s);
		status = clk_status_text(rc);
	}

report:

	/*
	 * READ AFTER THE CHANGE, so `clk_hz` is what the part is running at
	 * rather than what was asked for. On the refusal paths that is the old
	 * rate, and on the parked path it is the oscillator - in both cases
	 * the number a measurement should be labeled with.
	 */
	x8h7_coreclock_report(&r);

	/*
	 * Read after the report for the same reason the report is read after
	 * the change: if this attempt faulted, this reply is not what answers -
	 * the next boot's is, and then `clk_fault_step` is the field that says
	 * where it stopped.
	 */
	x8h7_coreclock_trace(&t);

	n = snprintk((char *)out, out_cap,
	             "clk_status %s\n"
	             "clk_hz %u\nclk_hclk_hz %u\nclk_divp %u\n"
	             "clk_boot_hz %u\nclk_loop_hz %u\n"
	             "clk_changes %u\nclk_unreachable %u\nclk_above_boot %u\n"
	             "clk_waitstates %u\nclk_parked %u\nclk_divp_refused %u\n"
	             "clk_loop_stuck %u\n"
	             /*
	              * THE TRIAL STATE. `clk_trial_armed 1` means the part
	              * returns to `clk_boot_hz` on its own unless `clk keep`
	              * arrives, and `clk_auto_reverts` is how many times it
	              * has. A rung that killed the link is counted here and
	              * nowhere else: the reply that would have reported it
	              * never reached anybody, so the count is the only record
	              * that the descent was tried at all.
	              */
	             "clk_trial_armed %u\nclk_trials %u\n"
	             "clk_auto_reverts %u\nclk_kept %u\n"
	             /* Core cycles, and they span three different rates - the
	              * old one, the oscillator and the new one - so this is an
	              * order of magnitude for the change's cost rather than a
	              * duration that converts to microseconds. */
	             "clk_last_cyc %u\n"
	             /*
	              * THE BREADCRUMB, WHICH SURVIVES WHAT THE COUNTERS ABOVE
	              * DO NOT. Those live in memory the startup code clears, so
	              * after the restart that a bad change causes they read the
	              * same as they do before the first attempt - which cost
	              * most of an afternoon on 2026-12-06 to establish by
	              * inference from register contents. These come from a
	              * section that is not cleared.
	              *
	              * `clk_trace_valid 0` means the block has never been
	              * written by this image and every field beside it is to be
	              * ignored. `clk_fault_step` is the step a previous attempt
	              * died at, and `m7/src/coreclock.h` names the numbers.
	              */
	             "clk_trace_valid %u\nclk_step %u\nclk_fault_step %u\n"
	             "clk_attempts %u\nclk_faults %u\n"
	             "clk_trace_target_hz %u\nclk_trace_from_hz %u\n"
	             "clk_trace_divp %u\n"
	             /*
	              * THREE REGISTERS AS THE SEQUENCE SAW THEM, IN HEX BECAUSE
	              * THEY ARE READ BIT BY BIT. Nothing outside the sequence can
	              * take these readings: it masks interrupts, stops the loop,
	              * writes, restarts it and waits for the lock, so by the time
	              * this reply is composed the loop is running again and the
	              * registers say what was left rather than what was passed
	              * through. On 2026-12-06 that gap turned a measured finding
	              * into a finding plus an inference.
	              *
	              * `clk_cr_off` should show `PLL1ON` and `PLL1RDY` clear,
	              * `clk_divr_written` should show the divider accepted with
	              * the loop stopped, and `clk_cr_on` should show the lock
	              * returned. They are the whole chain of the mechanism.
	              */
	             "clk_cr_off 0x%08x\nclk_divr_written 0x%08x\n"
	             "clk_cr_on 0x%08x\n"
	             /*
	              * THE VOLTAGE SCALE, decoded and raw. `clk_vos` is 0 to 3
	              * with 0 the overdrive scale, and 4 for a reading that names
	              * no scale. The two registers are what it was decoded from:
	              * scale 0 and scale 1 share a field value, so a reader
	              * checking the decoding needs `ODEN` beside it. The trace
	              * pair is the move the last attempt planned.
	              */
	             "clk_vos %u\nclk_vos_boot %u\n"
	             "clk_vos_changes %u\nclk_vos_stuck %u\n"
	             "clk_d3cr 0x%08x\nclk_pwrcr 0x%08x\n"
	             "clk_trace_vos_from %u\nclk_trace_vos_to %u\n"
	             /*
	              * THE MULTIPLIER, beside the divider above: `clk_loop_hz`
	              * is `clk_ref_hz` times `clk_muln`, and `clk_hz` is that
	              * over `clk_divp`. `clk_ref_hz 0` means the loop booted
	              * fractional and the multiplier is never changed.
	              */
	             "clk_muln %u\nclk_ref_hz %u\nclk_trace_muln %u\n",
	             status,
	             (unsigned)r.now_hz, (unsigned)r.hclk_hz, (unsigned)r.divp,
	             (unsigned)r.boot_hz, (unsigned)r.loop_hz,
	             (unsigned)r.changes, (unsigned)r.unreachable,
	             (unsigned)r.above_boot, (unsigned)r.waitstates,
	             (unsigned)r.parked, (unsigned)r.divp_refused,
	             (unsigned)r.loop_stuck,
	             (unsigned)r.trial_armed, (unsigned)r.trials,
	             (unsigned)r.auto_reverts, (unsigned)r.kept,
	             (unsigned)r.last_cyc,
	             (unsigned)(t.magic != 0u), (unsigned)t.step,
	             (unsigned)t.fault_step, (unsigned)t.attempts,
	             (unsigned)t.faults, (unsigned)t.target_hz,
	             (unsigned)t.from_hz, (unsigned)t.divp,
	             (unsigned)t.cr_after_off, (unsigned)t.divr_after_write,
	             (unsigned)t.cr_after_on,
	             (unsigned)r.vos, (unsigned)r.vos_boot,
	             (unsigned)r.vos_changes, (unsigned)r.vos_stuck,
	             (unsigned)r.d3cr, (unsigned)r.pwrcr,
	             (unsigned)t.vos_from, (unsigned)t.vos_to,
	             (unsigned)r.muln, (unsigned)r.ref_hz, (unsigned)t.muln);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_periph(void *ctx, const uint8_t *args, uint16_t args_len,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint8_t section = 0u;
	size_t used;
	int n;

	ARG_UNUSED(ctx);

	/*
	 * ONE SECTION PER REPLY, chosen by an optional argument byte. Every
	 * counter at once is over two kilobytes and a reply is one frame, so
	 * the sections are sized to fit: see periph_report().
	 */
	if (args_len > 1u) {
		return LINKV_S_BAD_ARGS;
	}
	if (args_len == 1u) {
		section = args[0];
	}
	if (section < PERIPH_REPORT_SECTIONS) {
		n = periph_report((char *)out, out_cap, section);
		if (n < 0) {
			return LINKV_S_TOO_BIG;
		}
		*out_len = (size_t)n;
		return LINKV_S_OK;
	}
	/* The section after the M4's: the watchdog's counters. */
	if (section == PERIPH_REPORT_SECTIONS + 1u) {
		n = wdog_report((char *)out, out_cap);
		if (n < 0) {
			return LINKV_S_TOO_BIG;
		}
		*out_len = (size_t)n;
		return LINKV_S_OK;
	}
	if (section != PERIPH_REPORT_SECTIONS) {
		return LINKV_S_BAD_ARGS;
	}
	n = m4link_report((char *)out, out_cap);
	if (n < 0) {
		return LINKV_S_TOO_BIG;
	}
	used = (size_t)n;
	n = snprintk((char *)&out[used], out_cap - used,
	             "m4_routed %u\nm4_refused %u\n",
	             (unsigned)m4_routed, (unsigned)m4_refused);
	if (n < 0 || (size_t)n >= out_cap - used) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = used + (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_adcdual(void *ctx, const uint8_t *args,
                            uint16_t args_len, uint8_t *out, size_t out_cap,
                            size_t *out_len)
{
	char cmd[16];
	size_t i = 0u;
	size_t k = 0u;
	int rc = 0;
	int n;
	int used;

	(void)ctx;

	while (i < args_len && args[i] == ' ') {
		i++;
	}
	while (i < args_len && args[i] != ' ' && k + 1u < sizeof(cmd)) {
		cmd[k++] = (char)args[i++];
	}
	cmd[k] = '\0';
	while (i < args_len && args[i] == ' ') {
		i++;
	}

	if (strcmp(cmd, "start") == 0) {
		uint32_t code = 0u;
		int digits = 0;

		while (i < args_len && args[i] >= '0' && args[i] <= '9' &&
		       digits < 2) {
			code = code * 10u + (uint32_t)(args[i++] - '0');
			digits++;
		}
		rc = (digits == 0) ? -EINVAL : adcdual_start((uint8_t)code);
	} else if (strcmp(cmd, "stop") == 0) {
		rc = adcdual_stop();
	} else if (k != 0u) {
		return LINKV_S_BAD_ARGS;
	}

	n = snprintk((char *)out, out_cap, "cmd_rc %d\n", rc);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	used = adcdual_report((char *)out + n, out_cap - (size_t)n);
	if (used < 0) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n + (size_t)used;
	return LINKV_S_OK;
}

#ifdef CONFIG_X8_BENCH_VERBS
static uint8_t verb_wdhang(void *ctx, const uint8_t *args, uint16_t args_len,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
	static const char *const names[WDOG_SOURCES] = { "bus", "periph" };
	enum wdog_source s;
	int n;

	ARG_UNUSED(ctx);
	if (args_len != 1u || (args[0] != '0' && args[0] != '1')) {
		return LINKV_S_BAD_ARGS;
	}
	s = (args[0] == '0') ? WDOG_BUS : WDOG_PERIPH;
	if (wdog_hang(s, WDHANG_DELAY_MS) != 0) {
		return LINKV_S_FAILED;
	}
	n = snprintk((char *)out, out_cap, "wdog_hang %s\nwdog_hang_in_ms %u\n",
	             names[s], (unsigned)WDHANG_DELAY_MS);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}
#endif /* CONFIG_X8_BENCH_VERBS */

static const struct linkv_row verb_rows[] = {
	{ LINKV_V_WHOAMI, LINKV_OPEN, "whoami", whoami_app_verb },
	{ V_PERIPH,       LINKV_OPEN, "periph", verb_periph },
	{ V_BLOCK,        LINKV_OPEN, "block",  verb_block },
	{ V_STATS,        LINKV_OPEN, "stats",  verb_stats },
	{ V_WIRE,         LINKV_OPEN, "wire",   verb_wire },
	{ V_EXCH,         LINKV_OPEN, "exch",   verb_exch },
	{ V_PROTO,        LINKV_OPEN, "proto",  verb_proto },
	{ V_DWT,          LINKV_OPEN, "dwt",    verb_dwt },
	{ V_CLK,          LINKV_OPEN, "clk",    verb_clk },
	{ V_ADCDUAL,      LINKV_OPEN, "adcdual", verb_adcdual },
#ifdef CONFIG_X8_BENCH_VERBS
	{ V_CRCPOL,       LINKV_OPEN, "crcpol", verb_crcpol },
	{ V_FLOWHOLD,     LINKV_OPEN, "flowhold", verb_flowhold },
	{ V_TXFILL,       LINKV_OPEN, "txfill", verb_txfill },
	{ V_WDHANG,       LINKV_OPEN, "wdhang", verb_wdhang },
#endif
};

/*
 * EVERY VERB NUMBER ONCE, CHECKED BY THE COMPILER. linkv_find returns the
 * first row that matches, so a second row on a taken number is never reached
 * and nothing at run time says so. A duplicate case label is a compile error,
 * so this switch refuses the build instead. It lists the bench verbs whether
 * or not they are built, so a number stays taken when they are left out.
 * Add a new verb's number here as well as to the table.
 */
static inline __unused void verb_numbers_are_unique(uint8_t v)
{
	switch (v) {
	case LINKV_V_WHOAMI: case V_BLOCK: case V_STATS: case V_WIRE:
	case V_EXCH: case V_CRCPOL: case V_FLOWHOLD: case V_PROTO:
	case V_TXFILL: case V_DWT: case V_CLK: case V_PERIPH:
	case V_ADCDUAL: case V_WDHANG:
	/* The Cortex-M4's numbers ride the same byte. */
	case M4_V_WHOAMI: case M4_V_BLOCK: case M4_V_STATS:
		break;
	default:
		break;
	}
}

/* A number in the M4's range is passed across before this table is read. */
#define V_OWN(v) BUILD_ASSERT((v) < M4_VERB_FIRST, #v " is in the M4's range")
V_OWN(V_BLOCK); V_OWN(V_STATS); V_OWN(V_WIRE); V_OWN(V_EXCH);
V_OWN(V_CRCPOL); V_OWN(V_FLOWHOLD); V_OWN(V_PROTO); V_OWN(V_TXFILL);
V_OWN(V_DWT); V_OWN(V_CLK); V_OWN(V_PERIPH); V_OWN(V_ADCDUAL);
V_OWN(V_WDHANG);


const struct linkv_table verb_table = {
	.rows = verb_rows,
	.count = ARRAY_SIZE(verb_rows),
	/* No hook: every verb above is LINKV_OPEN, including the ones that
	 * change state, and the root-only /dev/x8h7_ui is the access control.
	 * shared/linkverb.h, and docs/PROTOCOL.md, "Who may send a verb". */
	.authorized = NULL,
	.ctx = NULL,
};
