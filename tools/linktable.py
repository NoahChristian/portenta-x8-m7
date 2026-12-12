#!/usr/bin/env python3
"""Fill in the exchange length by link clock table, with check results.

SPDX-License-Identifier: MIT

    python tools/linktable.py --host H
    python tools/linktable.py --host H --sizes 256,1024 --clocks 25000000
    python tools/linktable.py --selftest

WHAT THIS ANSWERS. Until 2026-12-01 the exchange length was compiled into two
images, so every throughput figure in docs/MEASURED.md was taken at one
length and the size axis could not be swept at all. It is now a verb on the
coprocessor and a module parameter on the host, so both axes move without a
flash. This walks them and reports a rate with a check-error count beside it.

THE ERROR COUNT IS NOT A FOOTNOTE. A clock the link cannot carry produces the
highest rate in the table with every byte corrupt - measured on 2026-12-01 at
50 MHz, where 503 exchanges were checked and 503 refused while the engine rate
read as the best figure of the run. A throughput number without an error count
beside it is not a measurement of a link running faster than its vendor
configured it.

WHO CHANGES WHAT, AND WHY IT IS SPLIT THAT WAY. The length has to be armed
identically on both ends and cannot be handshaked, so it is commanded here:
the coprocessor over the byte pipe, then this end's module parameter, both
inside one session so the window where they disagree is under a second. The
clock needs no agreement, so the board-side script sweeps it. A bad clock
takes the byte pipe away, which is exactly why the length is never changed
while one is in effect.

ORDER MATTERS IN BOTH AXES. Sizes ascend because establishing a larger length
from a working smaller one is the ordinary path. Clocks ascend within a size
because a failing clock drives both ends to the 256-byte fallback, and after
that the group is over - the board-side script notices and says so, and this
side re-establishes the length before the next group.
"""

import argparse
import os
import pathlib
import random
import re
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

BOARD_SCRIPT = HERE / "board" / "linktable_board.py"
# Where the per-rung tables and the appended log live. Anchored on the repo,
# not the working directory, so a run started from anywhere adds to the same
# record instead of starting a second one wherever the shell happened to be.
MEASURED_DIR = HERE.parent / "docs" / "measured"
REMOTE = "/tmp/x8h7-linktable.py"
PARAM = "/sys/module/x8h7_drv/parameters"

# Powers of two from the fallback to the ceiling.
#
# THE TOP OF THE LADDER IS 65536 AS OF 2026-12-04, where it was 65532. The
# check field used to ride outside the length, two bytes of it, so a length
# had to leave room for them and the largest whole number of words that did
# was 65532. The check now occupies the last word INSIDE the length, so the
# length is simply the transfer and 65536 bytes is 16384 words. Rows in
# sweep_log.csv written before that date carry 65532 and were taken with a
# different arrangement on the wire; they are not the same point.
#
# THE REFERENCE SET, and a bare run produces it. Five lengths across the
# whole range by the six clocks below is the thirty-point table every
# comparison in docs/MEASURED.md is made against, so it is the default
# rather than something a caller has to remember to ask for. It was not,
# and the consequence is the paragraph in `write_results` about point
# counts: a two-point smoke test replaced the reference table.
SIZES = [256, 1024, 4096, 16384, 65536]

# The finer list, reachable as `--sizes fine`. It exists for the cost step at
# 512 and 32768 bytes, which only shows up with the neighboring lengths
# measured either side of it, and it is kept named rather than written out
# because a list spelled on the command line is a list nobody can tell was
# the same one next time.
#
# THE STEP AT 512 WAS THE BURST, NOT THE LENGTH. The controller picks its
# transfer burst from the length on the wire, and under the old arrangement
# 512 was the worst length in this list - a burst of two bytes against 27 at
# 1024 and 25 at 2048. Every length in this list now takes the largest burst
# the controller has, so a step measured here from 2026-12-04 onward is the
# length's own cost. Whether the old step survives the change is the first
# thing to read off a re-sweep.
SIZES_FINE = [256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536]

# ===========================================================================
# HOW THE CONTROLLER PICKS ITS BURST, and why that used to need a length
# ladder of its own.
# ===========================================================================
#
# THE CONTROLLER CHOOSES ITS BURST FROM THE LENGTH ON THE WIRE, not from
# anything configured. In spi-imx.c, per transfer:
#
#     for (i = fifo_size / 2; i > 0; i--)
#         if (!(sg_dma_len(last_sg) % (i * bytes_per_word)))
#             break;
#     spi_imx->wml = i ? i : 1;
#
# The largest divisor of the length, measured in words, that is 32 or less.
# The comment above it says what it is for - "to ensure no tail data" - so a
# length that factorizes badly is served in small bursts and the queue is
# refilled that many more times.
#
# WHAT CHANGED ON 2026-12-04, and it retired a whole command-line option.
# Two things moved together:
#
#   - The check field moved inside the length, so the wire length is the
#     exchange length and `WIRE_EXTRA` is zero.
#   - A word became four bytes rather than one, so a burst of 32 words is
#     128 bytes rather than 32.
#
# Under the old arrangement the wire length was the exchange plus two, the
# exchange was a multiple of four, so the wire length was always twice an odd
# number: 32 was unreachable and the reference lengths got three different
# bursts - 6 at 256, 27 at 1024, 6 at 4096, 6 at 16384, 31 at 65532. A
# row-to-row comparison in any table from before that date therefore mixes
# the length being varied with a burst that varied with it, and
# `SIZES_BURST = [308, 1052, 4152, 16428, 65532]` existed to hold the burst
# at 31 while the length moved. It is retired because every length that is a
# whole number of 32-word bursts - every multiple of 128 bytes, which both
# ladders above now are - takes the largest burst the part has. The ladder
# that was the workaround is the ordinary ladder now.
#
# `--sizes burst` is refused by name rather than silently ignored, because a
# line out of a shell history would otherwise sweep the round lengths while
# the operator believed it was sweeping the matched ones.

# The controller's queue depth, from `fifo_size` for this part in spi-imx.c.
# The burst search starts at half of it.
CTRL_FIFO = 64

# How many bytes the controller moves per word, from `t.bits_per_word = 32`
# in the driver. It is the multiplier between the burst the search finds,
# which counts words, and the burst in bytes that gets reported.
CTRL_WORD_BYTES = 4

# The check field rides INSIDE the exchange length as of 2026-12-04, in the
# last word of it, so the wire carries exactly the exchange length and
# nothing more. It was two for as long as the field sat outside. Kept as a
# name rather than deleted so the rows that were taken at two have something
# in the tree that says what the two was.
WIRE_EXTRA = 0


def transfer_burst(size, fifo=CTRL_FIFO, bytes_per_word=CTRL_WORD_BYTES):
    """The burst the controller will use for an exchange of `size` bytes.

    Returned in BYTES, which is what the `burst` column has always held and
    what can be compared against a row taken before the word width changed.
    The search itself counts words, so the two differ by the word size and
    the distinction is the whole point: 256 bytes gives a search result of 32
    whether a word is one byte or four, and only the byte figure - 32 against
    128 - says which width the part is actually running.

    Transcribed from spi-imx.c's per-transfer loop rather than measured, so
    this is a restatement of the controller's rule and not an opinion about
    it.
    """
    length = size + WIRE_EXTRA
    for i in range(fifo // 2, 0, -1):
        if length % (i * bytes_per_word) == 0:
            return i * bytes_per_word
    # `spi_imx->wml = i ? i : 1` - one word when nothing divided, which is
    # what a length that is not a whole number of words gets.
    return bytes_per_word

# The controller divides a 50 MHz root by an integer, so only 50/n exists and
# there is nothing at all between 25 and 50. Each request is a little above
# the target it means, because the controller rounds a request down and
# asking for exactly 16666666 can land on 12.5.
#
# 50 MHz WAS DROPPED FROM THIS LIST ON 2026-12-01, having been measured
# impossible rather than merely unexplored. Both datasheets cap this bus well
# below it - see docs/timing.md - and every cell at 50 MHz failed its check
# field, which then drove both ends to the fallback length and perturbed the
# cells after it. A column that cannot work and disturbs its neighbors is
# worth excluding by default; `--clocks` still reaches it for anyone who
# wants to reproduce the failure.
CLOCKS = [6300000, 8400000, 10000000, 12500000, 16700000, 25000000]

# What each request should resolve to, for the heading only. The rate that
# actually ran comes out of the fit at the bottom.
NOMINAL = {6300000: "6.25", 8400000: "8.33", 10000000: "10.0",
           12500000: "12.5", 16700000: "16.67", 25000000: "25.0",
           50000000: "50.0"}

SAFE_HZ = 25000000
FALLBACK = 256

# WHERE A RUN LEAVES THE LINK, and it is the fallback rather than 1024.
#
# This was `BOOT_DEFAULT = 1024`, describing a driver that booted at 1024.
# Driver patch 0021 retired that - `exchange_bytes` now defaults to
# `X8H7_EXCHANGE_FALLBACK` - and the coprocessor has always booted at
# `X8H7_DEFAULT_SUPERFRAME`, which is the fallback too. tools/linkpair.py
# checks that pair across the two trees and reports it agreed at 256 while
# this constant said otherwise.
#
# IT WENT UNNOTICED BECAUSE THE STEP USED TO FAIL. No length above the
# fallback could be established, so "putting the link back to the boot
# default" printed COULD NOT every time and left the link at 256 - which
# happened to be right. The moment the length axis worked the step succeeded,
# every sweep ended with the controller at 1024, and the next rung's flash
# booted a coprocessor at 256 against it.
#
# A mismatch there costs the whole rung at a slow core clock. The driver
# needs eight invalid exchanges to retreat, and at a 32 MHz core with a
# 6.3 MHz park those exchanges are 3.2 SECONDS apart - measured
# 2026-12-04 - so recovery takes about 26 seconds while `m7load gate` waits
# 2 seconds for a verb. The 32 MHz rung failed to gate twice for this and
# nothing about it was the rung.
END_AT = FALLBACK


# ==========================================================================
# THE TIMED WINDOW SCALES WITH THE CORE CLOCK, INVERSELY.
# ==========================================================================
#
# A fixed window measures a different thing at every rung. What each point
# collects is a COUNT - transfers, exchanges serviced, checks passed, checks
# failed - and a core running at a sixtieth of the reference clock services
# roughly a sixtieth of the exchanges in the same wall time. So a 2-second
# window that is a comfortable sample at 480 MHz is a thin one at 24 MHz and
# a handful of events at 8 MHz, and every figure derived from those counts -
# the error percentage above all - is correspondingly coarse.
#
# WHAT THAT COST, in the series taken on 0.1.8: the four fast rungs each
# returned 54 points and zero bad checks out of 45,000 to 67,000, while
# 16 MHz reported 19,104 bad of 23,851 and 8 MHz 19,131 of 21,121 over the
# same window. The slow rungs are not only worse, they are measured less
# precisely at the same time, which is the wrong way round: the interesting
# boundary is down there.
#
# SO THE WINDOW IS THE REFERENCE WINDOW TIMES THE CLOCK RATIO. Two seconds
# at 480 MHz, and a rung at a tenth of that clock gets ten times the wall
# time, so each point collects about the same number of events wherever it
# sits on the ladder. That is what makes the error percentages comparable
# down the series rather than merely tabulated side by side.
#
# It is NOT a correction for the exchange length, which also changes the
# event rate by two orders of magnitude across a sweep. Holding the event
# count equal across lengths as well would stretch the 65536-byte points of
# a slow rung into hours. The clock is the axis the series varies between
# runs and the one whose rungs are compared against each other, so it is the
# one that is normalized.
SWEEP_REF_MHZ = 480.0
SWEEP_REF_SECONDS = 2.0


def board_timeout(clocks, seconds, floor=900):
    """How long to let one board invocation run before giving up on it.

    One invocation sweeps every clock at ONE length, so the work is
    `clocks * seconds` of driven traffic plus per-point overhead -
    calibration, the two verb round trips that bracket the coprocessor's
    counters, and the park between clocks - which at a slow rung is itself
    seconds a point. Three times the driven time plus five minutes covers
    that with room to spare.

    THE FLOOR IS WHAT THIS USED TO BE, a flat 900 seconds, and it is kept so
    the fast rungs time out exactly as before. The scaling only ever raises
    it. Without it the window scaling would have turned the slow rungs from
    a thin measurement into a killed one: at 8 MHz six clocks at 120 seconds
    is 720 seconds of traffic alone, and the 900 would have fired partway
    through the last point of every length.
    """
    return max(floor, int(clocks * seconds * 3.0) + 300)


def dwell_seconds(core_mhz_value, ref_seconds=SWEEP_REF_SECONDS,
                  ref_mhz=SWEEP_REF_MHZ):
    """How long one point should drive traffic at this core clock.

    `(ref_seconds / core_mhz_value) * ref_mhz`, which is the reference
    window scaled by how much slower this rung is.

    Returns the reference window unchanged when the clock is not known. A
    core clock that could not be read is `None` here and -1 from the board -
    the sentinel `read_int_opt` writes - and -1 is truthy, so both are
    rejected by the same positive test rather than by a falsiness check.
    That sentinel has already been read as a second core clock once, which
    overwrote a rung's table.
    """
    if core_mhz_value is None:
        return ref_seconds
    try:
        mhz = float(core_mhz_value)
    except (TypeError, ValueError):
        return ref_seconds
    if not mhz > 0.0:
        return ref_seconds
    return (ref_seconds / mhz) * ref_mhz


def parse_row(line):
    """One ROW line from the board into a dictionary, or None."""
    if not line.startswith("ROW "):
        return None
    parts = line.split()
    if len(parts) < 4:
        return None
    row = {"size": int(parts[1]), "hz": int(parts[2])}
    if parts[3] == "aborted":
        row["aborted"] = " ".join(parts[4:]) or "unstated"
        return row
    for field in parts[3:]:
        if "=" not in field:
            continue
        key, value = field.split("=", 1)
        try:
            row[key] = float(value) if "." in value else int(value)
        except ValueError:
            row[key] = value
    return row


# A frame type the coprocessor does not implement. The framer counts it as
# unknown and consumes it, which is the ordinary path and what the traffic
# should exercise. T_REQUEST is 0x83 and T_REPLY is 0x04, so this collides
# with neither.
FILLER_TYPE = 0x7F
FILLER_PAYLOAD = 24


def filler_frame_hex():
    """One well-formed frame to repeat as the traffic payload.

    WHY NOT A COUNTING PATTERN, which is what this used at first. A payload
    with no preamble in it makes the far end's framer shift one byte and
    retry for every byte it receives, and that cost - 12.7 microseconds a
    byte, measured - swamped every load figure the sweep produced. The
    payload has to be something the protocol would actually carry.
    """
    import linkframe as lf
    return lf.encode(FILLER_TYPE, bytes(FILLER_PAYLOAD)).hex()


def wire_frame_hex(x8link):
    """The request frame that makes the coprocessor report its load counters.

    BUILT HERE AND PASSED DOWN AS HEX, because the frame format is already
    implemented and tested on this side and a second copy on the board would
    drift from it. The sequence byte is fixed rather than incremented: the
    board-side use scans the reply as text and does not match sequences, and
    a frame that changes per call could not be handed over once.
    """
    import linkframe as lf
    return lf.encode(x8link.T_REQUEST,
                     bytes([x8link.V_WIRE, 0x01])).hex()


def derive(row):
    """Add the figures worth reading from the raw deltas.

    Computed here rather than on the board so the board-side script stays a
    reporter of what it saw: every number below is a function of fields that
    were measured, and the arithmetic can be rechecked against the raw line.
    """
    if "aborted" in row or not row.get("transfers"):
        return row
    wall = row["wall_s"]
    row["us_per_xfer"] = wall / row["transfers"] * 1e6 if wall else 0.0
    row["wire_mbs"] = row["wire_bytes"] / wall / 1e6 if wall else 0.0
    row["payload_mbs"] = row["payload_bytes"] / wall / 1e6 if wall else 0.0
    row["bytes_per_xfer"] = row["wire_bytes"] / row["transfers"]
    if row.get("trx_n"):
        row["trx_us"] = row["trx_ns"] / row["trx_n"] / 1000.0
    else:
        row["trx_us"] = 0.0
    chk = row.get("crc_checked", 0)
    row["err_rate"] = (row.get("crc_errors", 0) / chk) if chk else None

    # THE LINUX FIGURE IS ONE CORE'S WORTH, not the chip's. The transfer runs
    # synchronously in the writing thread, so that thread's processor time is
    # the link's cost; the wait while the controller's direct memory access
    # runs is sleep and is correctly absent from it. Dividing by wall time
    # gives the fraction of one core the link consumes.
    if row.get("cpu_ns") is not None and wall:
        row["lin_pct"] = row["cpu_ns"] / 1e9 / wall * 100.0
    # The whole-chip figure, from the kernel's own accounting, which is in
    # ten-millisecond ticks and so is context rather than a headline.
    if row.get("busy_ticks") is not None and wall and row.get("cpus"):
        row["chip_pct"] = (row["busy_ticks"] / 100.0 / wall
                           / row["cpus"] * 100.0)
        row["irq_pct"] = row["irq_ticks"] / 100.0 / wall * 100.0
    # The coprocessor's figure, over the window its own counters bracket.
    #
    # THE TWO ARE NOT ADDED, and adding them was wrong. Both accumulators are
    # elapsed-time differences, so an interrupt that preempts the thread is
    # already inside the thread's own measurement; summing them counted that
    # part twice and produced 101.8%, which is how the double count announced
    # itself. The thread figure is the load, and the interrupt figure is a
    # component of it reported separately - except for interrupts that land
    # while the thread is blocked, which are in the second and not the first.
    #
    # AND IT IS DIVIDED BY ITS OWN EXCHANGE COUNT, NOT BY THE WINDOW. The
    # window those counters bracket is wider than the timed run by two verb
    # round trips, which at the long lengths cost hundreds of milliseconds,
    # so a percentage over it was diluted by a varying amount and the long
    # lengths read anywhere from 7% to 97% with no physical pattern. Busy
    # time per exchange cannot be distorted that way, and multiplying by the
    # exchange rate the timed run measured turns it back into a load.
    if row.get("co_exchanges", -1) > 0:
        row["co_us_per_xfer"] = row["co_thread_us"] / row["co_exchanges"]
        row["co_isr_us_per_xfer"] = row["co_isr_us"] / row["co_exchanges"]
        if row.get("us_per_xfer"):
            row["co_pct"] = (row["co_us_per_xfer"] / row["us_per_xfer"]
                             * 100.0)
            row["co_isr_pct"] = (row["co_isr_us_per_xfer"]
                                 / row["us_per_xfer"] * 100.0)
        # WHAT THE THREAD COSTS PER EXCHANGE IT ACTUALLY SERVICED, which is
        # the figure that compares across rows. An exchange that completed
        # while the previous one was still unserviced had its receive buffer
        # overwritten and cost the thread nothing, so dividing by every
        # completion understates the per-iteration cost by exactly the drop
        # fraction - and that is why some cells read almost exactly half.
        # ITERATIONS PER EXCHANGE, which is what makes the figures above
        # readable. At 1.0 the thread services one exchange per pass and
        # thread_us/exchanges is a cost. Above 1.0 that cost is overstated
        # by this ratio, and the two cannot be told apart without it.
        if row.get("co_iters", -1) >= 0:
            row["co_iters_per_xchg"] = (row["co_iters"]
                                        / row["co_exchanges"])
            row["co_us_per_iter"] = (row["co_thread_us"] / row["co_iters"]
                                     if row["co_iters"] else 0.0)
            row["co_consume_per_iter"] = (row["co_consume_us"]
                                          / row["co_iters"]
                                          if row["co_iters"] else 0.0)
            row["co_build_per_iter"] = (row["co_build_us"] / row["co_iters"]
                                        if row["co_iters"] else 0.0)
            # What the brackets did NOT account for: everything else in the
            # pass. Reported rather than left as a remainder a reader has
            # to compute, because its size is the whole question.
            row["co_other_per_iter"] = (row["co_us_per_iter"]
                                        - row["co_consume_per_iter"]
                                        - row["co_build_per_iter"])

        # INSIDE consume: the frame layer's feed, and the verb dispatch
        # nested inside that. Reported as three disjoint parts so they add
        # up: the superframe walk that reached the feed, the framer's own
        # work, and the verb. A reader given feed and verb separately has
        # to know which contains which, and would otherwise double count.
        if row.get("co_feed_us", -1) >= 0 and row.get("co_iters", 0) > 0:
            n = row["co_iters"]
            row["co_verb_per_iter"] = row["co_verb_us"] / n
            row["co_framer_per_iter"] = ((row["co_feed_us"]
                                          - row["co_verb_us"]) / n)
            row["co_walk_per_iter"] = ((row["co_consume_us"]
                                        - row["co_feed_us"]) / n)

        # PAYLOAD PER EXCHANGE, AND COST PER BYTE. Every figure above is
        # per exchange, and an exchange is not a fixed amount of work: the
        # byte pipe caps one WRITE at 1024 bytes but nothing caps how many
        # writes land in one longer exchange. Dividing by bytes is what
        # makes two lengths comparable at all.
        if row.get("co_feed_bytes", -1) >= 0 and row.get("co_iters", 0) > 0:
            row["co_bytes_per_iter"] = (row["co_feed_bytes"]
                                        / row["co_iters"])
            row["co_frames_per_iter"] = (row["co_feed_frames"]
                                         / row["co_iters"])
            # PARSER ENTRIES PER BYTE. About two per frame is the design:
            # one attempt that defers and one that completes. Far above
            # that means the loop is re-examining bytes, which is a
            # different defect from the same loop running slower.
            if row.get("co_parse_calls", -1) >= 0 \
                    and row["co_feed_bytes"] > 0:
                row["co_parse_per_byte"] = (row["co_parse_calls"]
                                            / row["co_feed_bytes"])
                if row.get("co_feed_frames", 0) > 0:
                    row["co_parse_per_frame"] = (row["co_parse_calls"]
                                                 / row["co_feed_frames"])
            if row["co_feed_bytes"] > 0:
                row["co_ns_per_feed_byte"] = (
                    (row["co_feed_us"] - row["co_verb_us"])
                    * 1000.0 / row["co_feed_bytes"])

        drops = row.get("co_dropped", -1)
        if drops >= 0:
            serviced = row["co_exchanges"] - drops
            row["co_drop_pct"] = drops / row["co_exchanges"] * 100.0
            if serviced > 0:
                row["co_us_per_serviced"] = row["co_thread_us"] / serviced
                row["co_serviced"] = serviced

    # Die temperatures, in degrees, or absent.
    #
    # A SENTINEL RATHER THAN A ZERO, because 0 degrees is a temperature. The
    # board side sends -100000 millidegrees when it could not read a sensor,
    # and the coprocessor's firmware sends a small negative value when its
    # own read failed - so anything below a plausible floor is "no reading"
    # and is left absent here rather than printed as a number.
    for key, out in (("lin_temp_mc", "lin_temp_c"),
                     ("lin_temp0_mc", "lin_temp0_c"),
                     ("co_temp_mc", "co_temp_c"),
                     ("co_temp0_mc", "co_temp0_c")):
        mc = row.get(key)
        if mc is not None and mc > -40000:
            row[out] = mc / 1000.0

    return row


def fit(points):
    """Least squares of microseconds per transfer against bytes per transfer.

    The slope is one over the bit rate and the intercept is the cost charged
    whatever the size. Two points are enough for a line and say nothing about
    whether it is one, so the count is reported with it.
    """
    n = len(points)
    if n < 3:
        return None
    sx = sum(p[0] for p in points)
    sy = sum(p[1] for p in points)
    sxx = sum(p[0] * p[0] for p in points)
    sxy = sum(p[0] * p[1] for p in points)
    denom = n * sxx - sx * sx
    if denom == 0:
        return None
    slope = (n * sxy - sx * sy) / denom
    intercept = (sy - slope * sx) / n
    if slope <= 0:
        return None
    # us per byte -> bytes per second -> bits per second
    return {"n": n, "mbits": 8.0 / slope, "fixed_us": intercept,
            "slope_us_per_byte": slope}


def selftest():
    """Check the parsing and the arithmetic without a board.

    A table generator that has never been run against known input is a tool
    whose first output is also its first test.
    """
    bad = 0
    line = ("ROW 1024 25000000 writes=100 transfers=200 wall_s=0.200000 "
            "wire_bytes=204800 payload_bytes=102000 trx_n=200 "
            "trx_ns=180000000 crc_checked=200 crc_errors=0 reverts=0 "
            "ctl_errors=0 ctl_timeouts=0 cpu_ns=40000000 busy_ticks=16 "
            "irq_ticks=2 idle_ticks=64 cpus=4 co_isr_us=10000 "
            "co_thread_us=20000 co_window_ms=200 co_exchanges=200 "
            "co_dropped=100 co_overruns=0 lin_temp_mc=61000 "
            "lin_temp0_mc=60500 co_temp_mc=46706 co_temp0_mc=-100000 "
            "co_cpu_hz=480000000 size_after=1024")
    row = derive(parse_row(line))
    checks = [
        ("size", row["size"] == 1024),
        ("clock", row["hz"] == 25000000),
        # 1024, not 1026: the check field is the last word INSIDE the
        # length as of 2026-12-04, so the wire carries the exchange and
        # nothing more.
        ("bytes per transfer", abs(row["bytes_per_xfer"] - 1024.0) < 1e-9),
        ("microseconds per transfer", abs(row["us_per_xfer"] - 1000.0) < 1e-6),
        ("wire rate", abs(row["wire_mbs"] - 1.024) < 1e-9),
        ("payload rate", abs(row["payload_mbs"] - 0.51) < 1e-9),
        ("driver transfer time", abs(row["trx_us"] - 900.0) < 1e-6),
        ("error rate", row["err_rate"] == 0.0),
        # 40 ms of processor time in a 200 ms window is a fifth of one core.
        ("Linux load on one core", abs(row["lin_pct"] - 20.0) < 1e-9),
        # 16 ticks is 160 ms, over 200 ms of wall across four cores.
        ("whole-chip load", abs(row["chip_pct"] - 20.0) < 1e-9),
        # 20000 us of thread time over 200 exchanges is 100 us each, against
        # a 1000 us exchange: a tenth of the core. The interrupt's 10000 us
        # is 50 us each, a component of that rather than an addition to it.
        ("coprocessor per exchange",
         abs(row["co_us_per_xfer"] - 100.0) < 1e-9),
        ("coprocessor load", abs(row["co_pct"] - 10.0) < 1e-9),
        ("the interrupt share of it", abs(row["co_isr_pct"] - 5.0) < 1e-9),
        # 100 of 200 completions were dropped, so 100 were serviced and each
        # cost 200 us - twice what dividing by every completion suggested.
        ("the drop fraction", abs(row["co_drop_pct"] - 50.0) < 1e-9),
        ("cost per exchange actually serviced",
         abs(row["co_us_per_serviced"] - 200.0) < 1e-9),
        ("the application processor's die temperature",
         abs(row["lin_temp_c"] - 61.0) < 1e-9),
        ("the coprocessor's die temperature",
         abs(row["co_temp_c"] - 46.706) < 1e-9),
        # -100000 is the board side saying it could not read a sensor. Zero
        # degrees is a temperature, so an unreadable sensor has to be absent
        # rather than a number.
        ("an unreadable sensor is absent, not zero",
         row.get("co_temp0_c") is None),
    ]
    # A row with no coprocessor sample must leave the figure absent rather
    # than report zero: an unanswered verb and an idle coprocessor are
    # different results.
    nos = derive(parse_row(
        "ROW 256 25000000 writes=10 transfers=10 wall_s=0.010000 "
        "wire_bytes=2560 payload_bytes=2470 trx_n=0 trx_ns=0 "
        "crc_checked=10 crc_errors=0 reverts=0 ctl_errors=0 ctl_timeouts=0 "
        "cpu_ns=1000000 busy_ticks=0 irq_ticks=0 idle_ticks=4 cpus=4 "
        "co_isr_us=-1 co_thread_us=-1 co_window_ms=-1 co_exchanges=-1 "
        "co_dropped=-1 co_overruns=-1 size_after=256"))
    checks.append(("an unanswered coprocessor leaves the load absent",
                   nos.get("co_pct") is None))
    aborted = parse_row("ROW 65536 50000000 aborted no_transfers")
    checks.append(("an aborted point parses",
                   aborted.get("aborted") == "no_transfers"))
    checks.append(("a comment is not a row", parse_row("# size 256") is None))

    # A line with a known slope: 1 microsecond per byte plus 50 fixed.
    pts = [(256.0, 306.0), (1024.0, 1074.0), (4096.0, 4146.0)]
    f = fit(pts)
    checks.append(("the fit finds the fixed cost",
                   f is not None and abs(f["fixed_us"] - 50.0) < 1e-6))
    checks.append(("the fit finds the rate",
                   f is not None and abs(f["mbits"] - 8.0) < 1e-6))
    checks.append(("two points do not make a fit", fit(pts[:2]) is None))

    # THE BURST RULE, BOTH ARRANGEMENTS, because the whole case for the word
    # change rests on it and it was only ever checked through a CSV column.
    # The old numbers are kept as cases so a row in sweep_log.csv from before
    # 2026-12-04 can still be explained by this file.
    for size, want in ((256, 128), (512, 128), (1024, 128), (2048, 128),
                       (4096, 128), (8192, 128), (16384, 128),
                       (32768, 128), (65536, 128)):
        checks.append(("a length that is a whole number of 32-word bursts "
                       "takes the largest burst: %d" % size,
                       transfer_burst(size) == want))
    # A length that is NOT a whole number of them, so the rule is seen to
    # produce something other than the maximum.
    checks.append(("192 bytes is 48 words, so 24 of them: a 96-byte burst",
                   transfer_burst(192) == 96))
    checks.append(("260 bytes is 65 words, so 13 of them: a 52-byte burst",
                   transfer_burst(260) == 52))
    # THE OLD ARRANGEMENT, reproduced by passing what it used: one byte per
    # word and the two check bytes outside the length. These are the figures
    # in docs/MEASURED.md and in every row written before the change.
    old = [(256, 6), (512, 2), (1024, 27), (4096, 6), (16384, 6),
           (65532, 31)]
    for size, want in old:
        checks.append(("the pre-2026-12-04 burst at %d was %d"
                       % (size, want),
                       transfer_burst(size + 2, bytes_per_word=1) == want))

    # The core clock reaches the row, because the Conditions block is the
    # only place a reader learns which one a sweep was taken at.
    checks.append(("the coprocessor core clock parses",
                   row.get("co_cpu_hz") == 480000000))
    checks.append(("an image that does not report it leaves it absent",
                   nos.get("co_cpu_hz") is None))

    # READING THE RATE OUT OF THE ANNOUNCEMENT, in every form the emitter
    # writes. `format_hz` has three, and the plain-hertz form is the one that
    # would read as a rate a million times too high if the unit were assumed
    # instead of matched.
    class _Rep(object):
        def __init__(self, value):
            self.value = value

        def get(self, label, default=None):
            return self.value if label == "boot clock" else default

    boot_cases = [
        ("480 MHz", 480.0),
        ("32 MHz", 32.0),
        ("7.500 MHz", 7.5),
        ("64000 kHz", 64.0),
        ("63999999 Hz", 63.999999),
        # NOT A RATE, so not a number. `unreported` is what the emitter
        # writes for a zero, and a bare figure has no unit to trust.
        ("unreported", None),
        ("", None),
        ("480", None),
        ("480 megahertz", None),
    ]
    for text, want in boot_cases:
        got = boot_mhz_of(_Rep(text))
        ok = (got is None and want is None) or (
            got is not None and want is not None and abs(got - want) < 1e-6)
        checks.append(("the boot clock %r reads as %s"
                       % (text, "absent" if want is None else want), ok))
    checks.append(("no report at all reads as absent",
                   boot_mhz_of(None) is None))
    # A PART AT ITS BOOTED RATE EMITS NO SUCH FIELD, which is the ordinary
    # case and the one that must not be read as a failure to look.
    checks.append(("an announcement without the field reads as absent",
                   boot_mhz_of(_Rep(None)) is None))

    # THE OVERWRITE GUARD, in both directions. A guard that has only been
    # seen to allow a write has not been tested.
    import tempfile
    with tempfile.TemporaryDirectory() as td:
        p = os.path.join(td, "r.md")
        header = ("# Link sweep results\n\nTaken 2026-12-01 15:21. 30 points"
                  " over 5 exchange length(s) and 6 requested clock(s).\n")
        with open(p, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(header)
        checks.append(("the prior point count is read back",
                       prior_points(p) == 30))
        write_results(p, [dict(row)], [1024], [25000000])
        with open(p, encoding="utf-8") as fh:
            checks.append(("a 1-point run does not replace a 30-point file",
                           fh.read() == header))
        write_results(p, [dict(row)], [1024], [25000000], force=True)
        with open(p, encoding="utf-8") as fh:
            after = fh.read()
        checks.append(("--force-results replaces it anyway",
                       after != header and "1 points over" in after))
        # THE UNIT IS IN THE LABEL, which is what this now asserts. It used
        # to be in the value - `| coprocessor core clock | 480 MHz |` - and
        # the tables below it carried no unit at all, so a reader who opened
        # the file on another machine had the method only in this source.
        checks.append(("and the core clock is recorded in it, with its unit",
                       "| coprocessor core clock, MHz | 480 |" in after))

        # ====================================================================
        # HOW THE CLOCK WAS REACHED, BOTH WAYS. A row that has only been seen
        # to stay away has not been tested, and this one is the whole reason
        # a commanded rung's table can be told from a built one's.
        # ====================================================================
        checks.append(("a booted rung's table says nothing about reaching it",
                       "how that clock was reached" not in after))
        global RUN_BOOT_MHZ                               # noqa: PLW0603
        saved_boot = RUN_BOOT_MHZ
        try:
            RUN_BOOT_MHZ = 480.0
            c = os.path.join(td, "commanded.md")
            write_results(c, [dict(row)], [1024], [25000000], force=True)
            with open(c, encoding="utf-8") as fh:
                commanded = fh.read()
            checks.append(("a commanded rung's table says it was commanded",
                           "| how that clock was reached | commanded over "
                           "the link and held; this image booted at 480 MHz."
                           in commanded))
            # NO ALL-CAPITAL WORD IN THE ROW, because the abbreviation gate
            # reads one as a term needing a glossary entry and refuses the
            # commit by name. Asserted so the emphasis cannot creep back.
            checks.append(("and carries no all-capital word for the gate",
                           not re.search(r"\b[A-Z]{3,}\b",
                                         commanded.split("how that clock")[1]
                                         .split("|\n")[0])))
            # AND IT REPORTS THE SCALE AS MEASURED, WITH THE REGISTERS. The
            # first version of this row told a reader the die temperature was
            # NOT comparable with a natively built rung's, on the reasoning
            # that the runtime path leaves the scale where boot put it. The
            # reasoning was sound and the premise was wrong: Zephyr pins the
            # top scale at every built rate, so both kinds of run sit at VOS0
            # and the column is comparable. Asserting the register values is
            # what stops that row drifting back to a plausible story.
            checks.append(("and it reports the scale with its registers",
                           "| voltage scale | scale 0, overdrive" in commanded
                           and "`PWR_D3CR` `VOS` `0b11`" in commanded
                           and "`SYSCFG_PWRCR` `ODEN` 1" in commanded))
            checks.append(("and says the die temperature IS comparable",
                           "die temperature included, is comparable"
                           in commanded))

            # ================================================================
            # AN IMAGE THAT REPORTS ITS SCALE GETS THE SCALE IT REPORTED, and
            # the measured row for older images must not appear beside it. The
            # values are a commanded 32 MHz at scale 3 as the firmware words
            # them, so the row is tested against the reply it will be fed.
            # ================================================================
            global RUN_VOS                                # noqa: PLW0603
            saved_vos = RUN_VOS
            try:
                RUN_VOS = parse_vos("clk_status report\nclk_vos 3\n"
                                    "clk_vos_boot 0\nclk_d3cr 0x00006000\n"
                                    "clk_pwrcr 0x00000080\n")
                checks.append(("a clk reply with all four scale fields parses",
                               RUN_VOS is not None))
                v = os.path.join(td, "vos.md")
                write_results(v, [dict(row)], [1024], [25000000], force=True)
                with open(v, encoding="utf-8") as fh:
                    scaled = fh.read()
                checks.append(("and its table reports the scale it was given",
                               "| voltage scale | scale 3, read off the "
                               "running part" in scaled
                               and "booted at scale 0" in scaled
                               and "`PWR_D3CR` 0x00006000" in scaled
                               and "`SYSCFG_PWRCR` 0x00000080" in scaled))
                checks.append(("and drops the row measured for older images",
                               "scale 0, overdrive, at this rung" not in scaled))
                checks.append(("and says the voltage moved with the clock",
                               "and the voltage scale with them" in scaled))
                # A reply missing either register is refused whole, so a
                # decoded scale is never printed without its evidence.
                checks.append(("a reply missing a register yields no scale",
                               parse_vos("clk_vos 3\nclk_vos_boot 0\n"
                                         "clk_d3cr 0x00006000\n") is None))
            finally:
                RUN_VOS = saved_vos
        finally:
            RUN_BOOT_MHZ = saved_boot

        # A NEGATIVE IDLE FRACTION IS NOT PUBLISHED, and one was: -129.5 in
        # measured_16MHz.md. A core whose busy time per serviced exchange
        # exceeds the controller's exchange period has no idle time, so the
        # cell reads 0.0 and the computed load is named underneath, where its
        # excess over 100 can be read as the artifact it is.
        # `co_pct` IS SET DIRECTLY, because it is what the writer consumes:
        # scaling co_thread_us here changed nothing, since the percentage was
        # derived before this point and carried on the row.
        over = dict(row)
        over["co_pct"] = 229.5
        q = os.path.join(td, "over.md")
        write_results(q, [over], [1024], [25000000], force=True)
        with open(q, encoding="utf-8") as fh:
            overtext = fh.read()
        idle_rows = [ln for ln in overtext.splitlines()
                     if ln.startswith("| 1024 |")]
        checks.append(("no cell in the results carries a negative percent",
                       not any("| -" in ln for ln in idle_rows)))
        checks.append(("an oversubscribed core reads 0.0 idle",
                       any("| 0.0 |" in ln for ln in idle_rows)))
        checks.append(("and the computed load is named under the table",
                       "computed load" in overtext
                       and "no idle time left" in overtext))
        # AND A HEALTHY POINT IS UNTOUCHED BY THE FLOOR.
        checks.append(("a core with headroom still reports it",
                       "computed load" not in after))
        # EVERY GRID NAMES ITS OWN CELLS. A table of bare integers under a
        # row of clock rates is the defect this guards: microseconds per
        # exchange and microseconds per byte look identical in one.
        checks.append(("every table states what its cells are",
                       "exchange bytes \\ microseconds per exchange" in after
                       and "exchange bytes \\ degrees Celsius" in after
                       and "exchange bytes \\ bad / checked" in after))
        checks.append(("and how the figure was measured",
                       after.count("*Measured as:*") >= 8))
        # A file that is not there is nothing to protect, not an error.
        q = os.path.join(td, "new.md")
        checks.append(("a missing file has no prior count",
                       prior_points(q) is None))
        write_results(q, [dict(row)], [1024], [25000000])
        checks.append(("so a short run still creates one",
                       os.path.exists(q)))

        # ===============================================================
        # THE APPENDING RECORD, and the three things that would ruin it.
        # ===============================================================
        import csv as _csv

        c = os.path.join(td, "log.csv")
        # A digest whose head and tail DIFFER, so a test that passes on the
        # tail cannot be passing on the head by accident. The old fixture was
        # 48 zeros after the head, which both truncations would have agreed
        # on at the wrong end.
        _digest = "48b451674aff65c4" + "0" * 32 + "beef1234cafe5678"
        ident = {"fw": "0.1.5",
                 "image_sha256": _digest,
                 "image_sha_tail": _digest[-SHA_TAIL:]}
        write_csv(c, [dict(row)], ident)
        write_csv(c, [dict(row)], ident)
        with open(c, encoding="utf-8", newline="") as fh:
            got = list(_csv.reader(fh))
        checks.append(("the csv is created with one header",
                       got[0] == CSV_COLUMNS))
        checks.append(("and APPENDS rather than replacing",
                       len(got) == 3))
        checks.append(("with no second header in the middle",
                       got[1] != CSV_COLUMNS and got[2] != CSV_COLUMNS))

        byname = dict(zip(CSV_COLUMNS, got[1]))
        checks.append(("every row carries a timestamp",
                       len(byname["stamp"]) >= 19))
        checks.append(("and the core clock it was taken at",
                       byname["core_mhz"] == "480"))
        # WHICH IMAGE TOOK IT, which is what 360 rows of the first file could
        # not say. Both halves, because they fail apart: the version is read
        # over the link and the digest out of the board's journal.
        checks.append(("the firmware version is in the row",
                       byname["fw"] == "0.1.5"))
        checks.append(("and the image digest's TAIL",
                       byname["image_sha_tail"] == "beef1234cafe5678"))
        # PROVING IT IS THE TAIL AND NOT THE HEAD, because a head-truncated
        # column would compare equal to the figure every other tool here
        # prints and would be read as agreeing with it.
        checks.append(("and it is the tail, not the head",
                       not byname["image_sha_tail"].startswith("48b45167")))
        checks.append(("sixteen characters, so two builds cannot collide",
                       len(byname["image_sha_tail"]) == SHA_TAIL))
        # NOT TWELVE, which is a bare MAC's shape and which the secrets gate
        # refused by name on every row of the file.
        checks.append(("and not twelve, which the secrets gate reads as a MAC",
                       SHA_TAIL != 12))
        # AN IDENTITY THAT COULD NOT BE READ IS EMPTY, NOT INVENTED. A
        # placeholder in these two columns would claim a build for a row.
        e = os.path.join(td, "noident.csv")
        write_csv(e, [dict(row)])
        with open(e, encoding="utf-8", newline="") as fh:
            anon = dict(zip(CSV_COLUMNS, list(_csv.reader(fh))[1]))
        checks.append(("an unreadable firmware version is left empty",
                       anon["fw"] == ""))
        checks.append(("an unreadable image digest is left empty",
                       anon["image_sha_tail"] == ""))
        checks.append(("and the rest of that row is still a measurement",
                       anon["core_mhz"] == "480"
                       and anon["wire_bytes"] == "1024"))
        # BOTH DIES, which is what the whole file is for comparing against.
        checks.append(("the application processor die is in the row",
                       byname["lin_temp_c"] == "61.000"))
        checks.append(("the coprocessor die is in the row",
                       byname["co_temp_c"] == "46.706"))
        checks.append(("a sensor that could not be read is left EMPTY, not "
                       "written as a temperature",
                       byname["co_temp0_c"] == ""))
        # The burst is derived, so it is checked against the one number
        # this file states independently.
        checks.append(("the controller burst is recorded per row",
                       byname["burst"] == str(transfer_burst(1024))))
        checks.append(("and the wire length, which is what the burst comes "
                       "from",
                       byname["wire_bytes"] == "1024"))
        # THE BURST IS REPORTED IN BYTES, AND THAT IS WHAT DISTINGUISHES A
        # 32-BIT WORD FROM AN 8-BIT ONE. The search returns 32 words at 1024
        # bytes either way; 128 here says the part is moving four bytes per
        # word, and 32 would mean the width did not take.
        checks.append(("the burst is in bytes, so the word width shows",
                       byname["burst"] == "128"))

        # A COLUMN ORDER THAT NO LONGER MATCHES MUST REFUSE. Appending under
        # a stale header is the one failure that makes the whole file lie,
        # and it would do it silently.
        d = os.path.join(td, "stale.csv")
        with open(d, "w", encoding="utf-8", newline="") as fh:
            fh.write("stamp,run_id\n")
        write_csv(d, [dict(row)])
        with open(d, encoding="utf-8", newline="") as fh:
            stale = list(_csv.reader(fh))
        checks.append(("a csv with a different column order is NOT appended",
                       len(stale) == 1))

        # And the per-rung name, which is what stops nine runs leaving one
        # table.
        checks.append(("the markdown is named for the core clock",
                       results_path(None, [dict(row)]) == "measured_480MHz.md"))
        checks.append(("an explicit --results still wins",
                       results_path("x.md", [dict(row)]) == "x.md"))
        # A ROW THAT DOES NOT REPORT THE CLOCK IS NOT A ROW THAT DISAGREES.
        # An older image answers no `cpu_hz` at all, and the rest of the
        # sweep still knows what it ran at, so the file is still named.
        checks.append(("a row with the field absent does not spoil the name",
                       results_path(None, [dict(row), dict(nos)])
                       == "measured_480MHz.md"))
        # TWO DIFFERENT CLOCKS IN ONE FILE IS THE REAL CASE, and it only
        # happens if the sweep spanned a reflash - which makes every
        # comparison in the file wrong, so it is not named for either.
        other = dict(row)
        other["co_cpu_hz"] = 240000000
        checks.append(("but two different clocks are not named for either",
                       results_path(None, [dict(row), other])
                       == "measured_unknown-clock.md"))

        # THE SENTINEL IS NOT A SECOND CLOCK, and treating it as one cost the
        # 24 MHz rung its table on 2026-12-04: the 16 MHz run resolved to the
        # same unknown-clock name and overwrote it, and 12 rows reached
        # sweep_log.csv with no core clock to attribute them to. The board
        # writes -1 when the coprocessor did not answer inside the window, so
        # a rung that answers at some points and not others is the ordinary
        # case at a slow core clock rather than a sweep that spanned a
        # reflash.
        absent = dict(row)
        absent["co_cpu_hz"] = -1
        checks.append(("a point whose core clock could not be read does not "
                       "unname the rung",
                       core_mhz([dict(row), absent]) == 480
                       and results_path(None, [dict(row), absent])
                       == "measured_480MHz.md"))
        mixed = os.path.join(td, "mixed.csv")
        write_csv(mixed, [dict(row), absent])
        with open(mixed, encoding="utf-8", newline="") as fh:
            back = [dict(zip(CSV_COLUMNS, r))
                    for r in list(_csv.reader(fh))[1:]]
        checks.append(("and every row of it carries that core clock",
                       len(back) == 2
                       and all(b["core_mhz"] == "480" for b in back)))
        checks.append(("a run where NO point reported it is still unnamed",
                       core_mhz([absent, dict(absent)]) is None))
        # STILL REFUSED when the readings really disagree, because narrowing
        # the filter is the edit that can quietly turn this check off.
        checks.append(("two real clocks are still refused with a sentinel "
                       "among them",
                       core_mhz([dict(row), other, absent]) is None))

        # WHERE A RUN LEAVES THE LINK. It has to be the length both ends boot
        # into, because the next thing that happens to this board is often a
        # reflash: the coprocessor comes up at the fallback and anything else
        # left in the driver is a mismatch that costs a whole rung at a slow
        # core clock. See END_AT.
        # THE RUN-START READING NAMES ROWS THE POINTS CANNOT. A slow rung
        # loses every coprocessor verb reply under load, and six such rows
        # went into the log unattributable on 2026-12-04.
        checks.append(("rows with no clock of their own take the run's "
                       "reading",
                       core_mhz([absent, dict(absent)], fallback=8) == 8))
        checks.append(("rows that do carry one are unaffected by it",
                       core_mhz([dict(row), absent], fallback=480) == 480))
        checks.append(("and a run-start reading that DISAGREES with the rows "
                       "names neither",
                       core_mhz([dict(row)], fallback=8) is None))
        checks.append(("with no reading either way it is still unnamed",
                       core_mhz([absent], fallback=None) is None))

        checks.append(("a run leaves the link at the fallback",
                       END_AT == FALLBACK))
        checks.append(("and the fallback is the length the tables call one",
                       FALLBACK == 256))

        # ==============================================================
        # THE TIMED WINDOW, which is now a function of the core clock.
        # ==============================================================
        checks.append(("the reference rung gets the reference window",
                       abs(dwell_seconds(480) - 2.0) < 1e-9))
        checks.append(("half the clock gets twice the window",
                       abs(dwell_seconds(240) - 4.0) < 1e-9))
        checks.append(("and a sixtieth of it gets sixty times",
                       abs(dwell_seconds(8) - 120.0) < 1e-9))
        # The whole point of the scaling, stated as the invariant rather
        # than as three separate numbers: clock times window is constant,
        # so the exchange count a point collects is too.
        checks.append(("clock times window is the same at every rung",
                       len({round(mhz * dwell_seconds(mhz), 6)
                            for mhz in (480, 240, 120, 64, 32, 24, 16, 8,
                                        4)}) == 1))
        # THE SENTINEL AGAIN. `co_cpu_hz = -1` is the board's "could not
        # read", -1 is truthy, and reading it as a clock once overwrote a
        # rung's table. A window scaled from it would be NEGATIVE, which
        # the board would take as a request to measure nothing.
        checks.append(("a core clock that could not be read takes the "
                       "reference window, not a negative one",
                       dwell_seconds(-1) == SWEEP_REF_SECONDS))
        checks.append(("and so does an absent one",
                       dwell_seconds(None) == SWEEP_REF_SECONDS))
        checks.append(("and so does a zero, which would divide",
                       dwell_seconds(0) == SWEEP_REF_SECONDS))

        # THE BOARD TIMEOUT HAS TO FOLLOW THE WINDOW, or the scaling
        # converts a thin measurement into a killed one.
        checks.append(("the fast rungs keep the flat timeout they had",
                       board_timeout(6, 2.0) == 900))
        checks.append(("a rung whose traffic alone exceeds it gets more",
                       board_timeout(6, 120.0) > 6 * 120.0))
        checks.append(("and the timeout never falls below the old floor",
                       min(board_timeout(6, dwell_seconds(mhz))
                           for mhz in (480, 240, 120, 64, 32, 24, 16, 8,
                                       4)) == 900))

    for name, ok in checks:
        if not ok:
            print("  FAILED: %s" % name)
            bad += 1
    print("selftest: %d of %d checks passed" % (len(checks) - bad,
                                                len(checks)))
    return 1 if bad else 0


def sudo(board, cmd, timeout=600):
    out, rc = board.sudo(cmd, timeout=timeout)
    return out, rc


def settle(board, client, x8link, tries=4):
    """Get the link answering again, from whatever the last point left.

    WHY THIS HAS TO RUN BEFORE EVERY COMMAND. A clock the link cannot carry
    leaves the two ends mismatched: the coprocessor reaches the 256-byte
    fallback after eight failed checks, and this end is still on the group's
    length until its own run of eight completes. In between, nothing can be
    commanded, because commanding needs the byte pipe.

    256 is the one length that needs no agreement - both builds have always
    known it - so this writes it here, generates a little traffic, and asks
    again. Found necessary on 2026-12-01, when the sweep reached the 50 MHz
    column at 512 bytes and then threw on the next group's first command.
    """
    for attempt in range(tries):
        try:
            client.request(x8link.V_WHOAMI, b"")
            return None
        except Exception:                                   # noqa: BLE001
            pass
        sudo(board, "sh -c 'echo %d > %s/exchange_bytes'" % (FALLBACK, PARAM),
             timeout=60)
        # Traffic at the fallback, so both ends get exchanges to agree on.
        sudo(board, "sh -c 'for i in 1 2 3 4 5 6 7 8 9 10; do "
                    "timeout 2 cat /sys/kernel/x8h7_firmware/version "
                    ">/dev/null 2>&1 || true; done'", timeout=90)
        time.sleep(0.5 * (attempt + 1))
    try:
        client.request(x8link.V_WHOAMI, b"")
        return None
    except Exception as exc:                                # noqa: BLE001
        return ("the link did not answer after %d attempts at the %d-byte "
                "fallback: %s" % (tries, FALLBACK, exc))


def exch_frame_hex(x8link, size):
    """The request frame that commands the coprocessor to `size` BYTES.

    Built here, like every other frame handed to the board, so there is one
    implementation of the format. The length is decimal text because that is
    what the verb parses, and it is in bytes because that is the unit the
    verb publishes - the coprocessor divides by the word size itself.
    """
    import linkframe as lf
    return lf.encode(x8link.T_REQUEST,
                     bytes([x8link.V_EXCH, 0x01])
                     + str(size).encode("ascii")).hex()


def establish(board, client, x8link, size, park_hz=SAFE_HZ, verbose=True):
    """Put both ends at `size` and prove they agree.

    Returns None when it worked, or a sentence saying what stopped it.

    ==================================================================
    BOTH WRITES HAPPEN ON THE BOARD, IN ONE PROCESS. 2026-12-04.
    ==================================================================

    This used to command the coprocessor from here, over the link, and then
    write the controller's module parameter over the network shell. Those are
    two round trips, tens of milliseconds apart, and the link is mismatched
    for the whole gap. A mismatch costs each end eight invalid exchanges
    before it retreats to the fallback, and eight exchanges is about two
    milliseconds - so the gap lost that race by more than an order of
    magnitude and BOTH ends reverted, each correctly, each because the other
    had. The sweep printed "this end reads 256 after being set to 512" for
    every length above the fallback, and the one length that appeared to work
    was the fallback itself, because that is where the failure lands.

    So the pair of writes is pushed down to the board as `--establish`, where
    they are consecutive statements. See `establish_locally` in
    tools/board/linktable_board.py.

    THE READ-BACK IS STILL DONE FROM HERE, through the real frame decoder,
    and that is deliberate: the board scans the reply as text, so a
    disagreement between the two readings is visible rather than silent.
    """
    why = settle(board, client, x8link)
    if why is not None:
        return why
    try:
        # `--clocks` IS REQUIRED BY THE BOARD SCRIPT and is unused on this
        # path, so it is passed as the rate already in force rather than
        # made optional - this call must not be able to change the clock.
        # IT IS THE RUN'S PARK RATE, NOT THE MODULE DEFAULT. A rung swept
        # with --safe-hz lowered is parked below 25 MHz, so naming SAFE_HZ
        # here would have stated a rate the link was not at, in the one
        # argument whose whole purpose is to name the rate it is at.
        out, rc = sudo(board, "python3 %s --size %d --clocks %d "
                              "--establish %d "
                              "--establish-frame %s --wire-frame %s"
                       % (REMOTE, size, park_hz, size,
                          exch_frame_hex(x8link, size),
                          wire_frame_hex(x8link)),
                       timeout=120)
    except Exception as exc:                                # noqa: BLE001
        return "the board-side establish raised %s: %s" % (
            type(exc).__name__, exc)

    line = None
    for text in out.splitlines():
        if text.startswith("ESTABLISH "):
            line = text
    if line is None:
        # THE WHOLE OUTPUT, NOT THE FIRST 160 CHARACTERS. A truncated slice
        # showed only the board script's usage banner and hid the one line
        # underneath it that named the missing argument, so the failure read
        # as a stale script on the board rather than a wrong call from here.
        return ("the board-side establish said nothing this understands:\n"
                + "\n".join("    " + t for t in out.strip().splitlines()))
    got = {}
    for pair in line.split()[1:]:
        if "=" in pair:
            k, v = pair.split("=", 1)
            got[k] = v
    if "error" in got:
        return "the board-side establish failed: %s" % got["error"]

    def as_int(name):
        try:
            return int(got.get(name, ""))
        except ValueError:
            return None

    host_at, co_said = as_int("host"), as_int("co")
    if host_at is None:
        return "could not read this end's length back: %r" % line
    if host_at != size:
        return "this end reads %d after being set to %d" % (host_at, size)
    # The board's own reading of the far end, kept because a disagreement
    # with the decoded reading below is worth seeing rather than averaging.
    if verbose and co_said is not None and co_said != size:
        print("  the board read the far end as %d; checking with the "
              "decoder" % co_said)

    # Give the link a few exchanges at the new length before believing it.
    for _ in range(3):
        try:
            client.request(x8link.V_WHOAMI, b"")
        except Exception:                                   # noqa: BLE001
            pass

    try:
        status, rep = client.request(x8link.V_WIRE, b"")
    except Exception as exc:                                # noqa: BLE001
        return "the coprocessor stopped answering at %d: %s" % (size, exc)
    co_at = None
    for line in rep.decode("utf-8", "replace").splitlines():
        p = line.split()
        if len(p) == 2 and p[0] == "exchange_bytes":
            co_at = int(p[1])
    if co_at != size:
        return "the coprocessor reads %s after being told %d" % (co_at, size)
    if verbose:
        print("  both ends at %d" % size)
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--host")
    ap.add_argument("--sizes",
                    help="comma-separated exchange lengths, or `fine` for "
                         "the nine-length list that resolves the cost step "
                         "at 512 and 32768 bytes. `burst` is retired: every "
                         "length in both lists now takes the controller's "
                         "largest transfer burst, so there is nothing for a "
                         "separate matched ladder to hold still")
    ap.add_argument("--clocks", help="comma-separated requested clocks in Hz")
    ap.add_argument("--seconds", type=float, default=None,
                    help="roughly how long each point drives traffic. The "
                         "default SCALES WITH THE CORE CLOCK - %.1f seconds "
                         "at %d MHz and proportionally longer below it, so a "
                         "point collects about the same number of exchanges "
                         "at every rung and the error percentages are "
                         "comparable down the series. Pass a number to hold "
                         "the window fixed instead"
                         % (SWEEP_REF_SECONDS, int(SWEEP_REF_MHZ)))
    ap.add_argument("--raw", help="write every board line to this file")
    ap.add_argument("--results", default=None,
                    help="markdown file to REWRITE with the tables; it is "
                         "replaced rather than appended, so it always "
                         "describes one run. The default is named for the "
                         "coprocessor core clock the run was taken at - "
                         "measured_480MHz.md and so on - so a sweep across "
                         "clocks leaves one file per rung instead of eight "
                         "lost ones")
    ap.add_argument("--csv", default=str(MEASURED_DIR / "sweep_log.csv"),
                    help="comma-separated file that is ALWAYS APPENDED, one "
                         "row per point, with a timestamp and both die "
                         "temperatures. This is the record across runs; the "
                         "markdown above is one run. Pass an empty string to "
                         "write none")
    ap.add_argument("--no-results", action="store_true",
                    help="do not write the markdown file")
    ap.add_argument("--writers", type=int, default=1,
                    help="concurrent writers on the board. More than one "
                         "was measured to change nothing, because the "
                         "driver transfers each write as its own exchange; "
                         "see the note on WRITERS in linktable_board.py")
    ap.add_argument("--safe-hz", type=int, default=SAFE_HZ,
                    help="the rate to park the link at between groups, "
                         "which is where each length is commanded. The "
                         "default was chosen at a fast core clock and is "
                         "NOT safe at every rung: a 32 MHz core does not "
                         "decode a 25 MHz bus at all, so parking there "
                         "refuses every length. Lower it to a rate the rung "
                         "under test can service")
    ap.add_argument("--order", choices=("ascending", "shuffle"),
                    default="ascending",
                    help="the order the CLOCKS are driven in within each "
                         "length group. `ascending` is the documented "
                         "default and the one every recorded rung was taken "
                         "at. `shuffle` randomizes them with the highest "
                         "clock pinned first, which separates a per-point "
                         "warm-up effect from a real clock effect: a run "
                         "whose errors stay on the first two points "
                         "whatever clock those are is reporting the order, "
                         "not the rate. Lengths stay ascending either way, "
                         "because establishing a longer length from a "
                         "working shorter one is the path that works and "
                         "moving both axes at once answers neither")
    ap.add_argument("--seed", type=int, default=None,
                    help="the seed for --order shuffle, so a run can be "
                         "repeated exactly. One is chosen and printed when "
                         "this is left out, because an order nobody wrote "
                         "down cannot be compared against the next run")
    ap.add_argument("--force-results", action="store_true",
                    help="replace the markdown file even when it already "
                         "describes more points than this run produced")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.host:
        print("linktable: --host is required unless --selftest",
              file=sys.stderr)
        return 2

    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("linktable: set X8_PASSWORD", file=sys.stderr)
        return 2

    if not args.sizes:
        sizes = list(SIZES)
    elif args.sizes == "fine":
        sizes = list(SIZES_FINE)
    elif args.sizes == "burst":
        # REFUSED, NOT IGNORED. The matched ladder existed to hold the
        # controller's burst still while the length moved; both default
        # ladders hold it at the maximum now, so a run asking for it would
        # get the round lengths while the operator believed otherwise.
        print("linktable: --sizes burst is retired. The check field moved "
              "inside the length and a word is four bytes, so every length "
              "in `fine` and in the reference set already takes the largest "
              "burst the controller has. Use `fine`, or name the lengths.",
              file=sys.stderr)
        return 2
    else:
        sizes = [int(s) for s in args.sizes.split(",")]
    clocks = ([int(c) for c in args.clocks.split(",")] if args.clocks
              else list(CLOCKS))
    sizes.sort()
    clocks.sort()

    # THE TABLE AXES STAY SORTED AND THE RUN ORDER IS A SEPARATE LIST, so a
    # shuffled run produces a table that reads the same as every other one.
    # The order it was actually driven in is printed and recorded instead of
    # being inferred from the table, which cannot show it.
    run_clocks = list(clocks)
    seed = args.seed
    if args.order == "shuffle":
        if seed is None:
            seed = random.randrange(1 << 30)
        rest = run_clocks[:-1]
        random.Random(seed).shuffle(rest)
        run_clocks = run_clocks[-1:] + rest
        print("clock order within each length group: %s  (seed %d)"
              % (", ".join("%.2f" % (c / 1e6) for c in run_clocks), seed))

    import m7load
    import x8link

    board = m7load.Board(args.host, pw)
    transport = x8link.RelayOverSsh(args.host, pw)
    client = x8link.Client(transport)

    rows = []
    # GATHERED INSIDE THE TRY BELOW, BUT DECLARED HERE, because the csv is
    # written after the link has been closed and a sweep that aborted partway
    # still has rows worth keeping. Empty is the honest value if the run
    # never got far enough to ask.
    ident = {}
    # OPENED BEFORE THE FIRST MEASUREMENT AND FLUSHED PER LINE. The first
    # full run of this tool threw on the group after the 50 MHz column and
    # lost every row it had already taken, because the file was written after
    # the loop. A sweep that discards its results when a later step fails is
    # a sweep that has to be run again from the start.
    raw = None
    if args.raw:
        raw = open(args.raw, "w", encoding="utf-8", newline="\n")
    try:
        print("=== pushing the board-side measurement")
        with open(BOARD_SCRIPT, "rb") as fh:
            blob = fh.read()
        # COMPILED HERE, NOT PARSED. `ast.parse` accepts a global declared
        # after the name it governs has been used; `compile` is what rejects
        # it. The difference cost a whole run: the script was pushed, failed
        # on the board, and reported only an exit status.
        try:
            compile(blob.decode("utf-8"), str(BOARD_SCRIPT), "exec")
        except SyntaxError as exc:
            print("linktable: %s will not compile: %s at line %s"
                  % (BOARD_SCRIPT.name, exc.msg, exc.lineno),
                  file=sys.stderr)
            return 2
        board.put(blob, REMOTE, 0o755)
        print("  %s, compiles here before it is sent" % REMOTE)

        print("")
        print("=== which image is taking this sweep")
        ident = run_identity(board, client, m7load)

        # WHETHER THE RUNG WAS COMMANDED OR BOOTED INTO. See RUN_BOOT_MHZ.
        # Taken from the announcement `run_identity` has already read, so it
        # costs no second round trip and cannot disagree with the version in
        # the rows.
        global RUN_BOOT_MHZ                               # noqa: PLW0603
        RUN_BOOT_MHZ = ident.get("boot_mhz")
        if RUN_BOOT_MHZ is not None:
            print("  this image BOOTED at %.4g MHz, so the rung below was "
                  "commanded at runtime and held" % RUN_BOOT_MHZ)

        # THE CORE CLOCK, ONCE, WHILE THE LINK IS IDLE. See RUN_CORE_MHZ.
        global RUN_CORE_MHZ                               # noqa: PLW0603
        try:
            _, rep = client.request(x8link.V_WIRE, b"")
            for line in rep.decode("utf-8", "replace").splitlines():
                parts = line.split()
                if len(parts) == 2 and parts[0] == "cpu_hz":
                    RUN_CORE_MHZ = round(int(parts[1]) / 1e6)
        except Exception as exc:                          # noqa: BLE001
            print("  the core clock could not be read before the sweep "
                  "(%s); rows will carry whatever the points report" % exc)
        if RUN_CORE_MHZ is not None:
            print("  the part reports %d MHz before any traffic, which names "
                  "the rows a slow rung cannot" % RUN_CORE_MHZ)

        # AND THE VOLTAGE SCALE, from `clk` with no argument, which changes
        # nothing. See RUN_VOS.
        global RUN_VOS                                    # noqa: PLW0603
        try:
            _, rep = client.request(x8link.V_CLK, b"")
            RUN_VOS = parse_vos(rep.decode("utf-8", "replace"))
        except Exception as exc:                          # noqa: BLE001
            print("  the voltage scale could not be read before the sweep "
                  "(%s)" % exc)
        if RUN_VOS is not None:
            print("  voltage scale %s, booted at %s (PWR_D3CR %s, "
                  "SYSCFG_PWRCR %s)"
                  % tuple(RUN_VOS[k] for k in VOS_KEYS))
        else:
            print("  this image does not report its voltage scale; the "
                  "table records the scale measured for such images")

        # AND IT SETS THE TIMED WINDOW, unless one was asked for. See
        # dwell_seconds: the window is scaled so each point collects about
        # the same number of exchanges whatever the rung, because every
        # figure a point reports is derived from a count.
        if args.seconds is None:
            args.seconds = dwell_seconds(RUN_CORE_MHZ)
            if RUN_CORE_MHZ is None:
                print("  the window stays at the reference %.2f s a point, "
                      "because the core clock could not be read and a guess "
                      "at it would misstate what the window was"
                      % args.seconds)
            else:
                print("  %.2f s a point, scaled from %.1f s at %d MHz, so "
                      "this rung collects about as many exchanges a point as "
                      "the fast ones do"
                      % (args.seconds, SWEEP_REF_SECONDS,
                         int(SWEEP_REF_MHZ)))
        else:
            print("  %.2f s a point, as asked for rather than scaled from "
                  "the core clock" % args.seconds)

        # =============================================================
        # THE LENGTH AXIS MUST HAVE BEEN PROVEN ON THIS CODE, and there
        # is deliberately no flag to skip it.
        # =============================================================
        #
        # On 2026-12-04 this tool swept four core-clock rungs while eight
        # of its nine lengths were refusing to establish. It reported that
        # correctly - SKIPPED, eight times a rung - and wrote four tables
        # of six points at one length, each of which reads as a rung
        # measurement because nothing but the row count distinguishes it.
        # docs/measured/sweeps/coreclock-60mhz.md is the same board carrying
        # five lengths on 2026-12-01, so the capability is real and its loss
        # is a regression rather than a limit of the part.
        #
        # The gate is tools/linklen.py and it runs at a fast core clock,
        # because the length axis belongs to the code while the rungs
        # measure what the silicon carries. Its record is keyed on the
        # firmware version for the same reason: every rung in a series is
        # a separate build whose only difference is a clock divider.
        import linklen
        state, attested = linklen.attest_lookup(ident.get("fw", ""),
                                                ident.get("image_sha256",
                                                          ""))
        if state == "passed":
            print("  the length axis was proven on this build: %s"
                  % attested["stamp"])
        elif state == "version":
            # NAMED RATHER THAN FOLDED INTO A PASS. The attested build and
            # this one share a version, which in a rung series means they
            # differ by a clock divider - and the operator is the one who
            # knows whether that is all they differ by.
            print("  the length axis was proven on ANOTHER BUILD of fw %s "
                  "(%s, %d MHz, image %s)"
                  % (ident.get("fw", ""), attested["stamp"],
                     int(attested["core_mhz"]),
                     attested.get("image_sha_tail") or "(unreported)"))
        else:
            print("")
            print("linktable: REFUSED. The length axis has no recorded "
                  "pass for fw %r." % ident.get("fw", ""))
            if state == "failed":
                print("    The last record for it is a FAILURE, %s, at "
                      "lengths: %s"
                      % (attested["stamp"], attested["lengths"]))
            elif state == "partial":
                # A REDUCED PASS IS NOT A PASS OF THIS GATE, and before
                # 2026-12-05 it was accepted as one: the lookup took the last
                # row whose result was `pass` without reading its lengths, so
                # a single-length run shadowed the full ladder and this line
                # printed "proven on this build".
                print("    There IS a pass for it, %s, over lengths %s and "
                      "directions %s"
                      % (attested["stamp"], attested["lengths"],
                         attested.get("directions") or "(none recorded)"))
                gone = linklen.missing_lengths(attested)
                if gone:
                    print("    It does not cover lengths: %s"
                          % ", ".join(str(s) for s in gone))
                gone = linklen.missing_directions(attested)
                if gone:
                    print("    It does not cover directions: %s"
                          % ", ".join(gone))
                print("    A pass over a subset attests to that subset.")
            print("    A sweep of the lengths that happen to work is a "
                  "measurement of those lengths, not of the envelope.")
            print("    Run this first, at 64 MHz or above:")
            print("      python tools/linklen.py --host %s" % args.host)
            return 4

        frame_hex = wire_frame_hex(x8link)
        filler_hex = filler_frame_hex()
        print("  the coprocessor's load is sampled from the board, with a "
              "frame built here")
        print("  the traffic carries a well-formed frame of type 0x%02X, "
              "which the far end counts as unknown" % FILLER_TYPE)

        print("")
        print("=== the clock is left at %d between groups, because that is "
              "where" % args.safe_hz)
        print("    the length can still be commanded")
        if args.safe_hz != SAFE_HZ:
            print("    (lowered from the %d default for this rung's "
                  "envelope)" % SAFE_HZ)

        for size in sizes:
            print("")
            print("=== exchange length %d" % size)
            try:
                why = establish(board, client, x8link, size, args.safe_hz)
            except Exception as exc:                        # noqa: BLE001
                why = "establishing it raised %s: %s" % (type(exc).__name__,
                                                         exc)
            if why is not None:
                print("  SKIPPED: %s" % why)
                continue

            try:
                out, rc = sudo(board, "python3 %s --size %d --clocks %s "
                                      "--seconds %.2f --wire-frame %s "
                                      "--payload-hex %s --writers %d "
                                      "--safe-hz %d --keep-order"
                               % (REMOTE, size,
                                  ",".join(str(c) for c in run_clocks),
                                  args.seconds, frame_hex, filler_hex,
                                  args.writers, args.safe_hz),
                               timeout=board_timeout(len(run_clocks),
                                                     args.seconds))
            except Exception as exc:                        # noqa: BLE001
                print("  the board-side run raised %s: %s"
                      % (type(exc).__name__, exc))
                continue
            for line in out.splitlines():
                if raw is not None:
                    raw.write(line + "\n")
                    raw.flush()
                row = parse_row(line)
                if row is None:
                    # EVERY LINE IS SHOWN, not only the ones this understands.
                    # The first run of this tool dropped a Python traceback
                    # from the board because it matched neither a row nor a
                    # comment, so the only symptom was an exit status and the
                    # reason was sitting in the output being discarded.
                    if line.strip():
                        print("  %s" % line)
                    continue
                row = derive(row)
                rows.append(row)
                if "aborted" in row:
                    print("  %-8s %-6s  aborted: %s"
                          % (row["size"], NOMINAL.get(row["hz"], row["hz"]),
                             row["aborted"]))
                else:
                    print("  %-8s %-6s  %8.1f us  %6.3f MB/s wire  "
                          "%7.1f B/xfer  %5d/%-5d checks bad"
                          % (row["size"], NOMINAL.get(row["hz"], row["hz"]),
                             row["us_per_xfer"], row["wire_mbs"],
                             row["bytes_per_xfer"],
                             row.get("crc_errors", 0),
                             row.get("crc_checked", 0)))
            if rc != 0:
                print("  (the board-side script exited %d)" % rc)

        print("")
        print("=== putting the link back to the %d-byte fallback, which is "
              "what both ends boot into" % END_AT)
        why = establish(board, client, x8link, END_AT, args.safe_hz)
        if why is not None:
            print("  COULD NOT: %s" % why)
            print("  Write %d to %s/exchange_bytes and command the "
                  "coprocessor with x8link exch %d."
                  % (FALLBACK, PARAM, FALLBACK))
    finally:
        if raw is not None:
            raw.close()
            print("  raw board output in %s" % args.raw)
        try:
            transport.close()
        finally:
            board.close()

    report(rows, sizes, clocks)

    # THE CSV FIRST, because it appends and therefore cannot be refused.
    # The markdown file can decline to overwrite a fuller run; this one adds
    # to the record whatever else happens, so a run whose markdown was held
    # back is still in the history.
    if args.csv:
        write_csv(args.csv, rows, ident)

    if not args.no_results:
        out = results_path(args.results, rows)
        if not args.results:
            out = str(MEASURED_DIR / out)
        write_results(out, rows, sizes, clocks, args.force_results)
    return 0


# THE CORE CLOCK READ ONCE, OVER AN IDLE LINK, AT THE START OF THE RUN.
#
# `core_mhz` below takes it out of the rows, where it rides on a coprocessor
# verb reply sampled around each timed point. At a slow rung that reply does
# not arrive under load: the 8 MHz sweep on 2026-12-04 recorded six real
# points and not one of them carried a clock, so every row went into
# sweep_log.csv with the column empty and the table was named
# measured_unknown-clock.md. Six rows that cannot be attributed to a rung are
# six rows nobody can use.
#
# The verb DOES answer when the link is idle - `m7load gate` passed at that
# same rung minutes earlier - so the clock is read once here and used when the
# rows say nothing. Kept as a module global rather than threaded through four
# signatures, and set only in main, so the selftest can drive `core_mhz`
# directly without it.
RUN_CORE_MHZ = None

# AND THE RATE THE IMAGE BOOTED AT, WHICH IS A SECOND FACT SINCE 2026-12-06.
#
# The core clock is now commandable at runtime, so a rung is no longer a
# property of the build and two images can both report 32 MHz while differing
# in how they got there. The announcement carries `boot clock` beside `core
# clock` only when the two differ, so the presence of that field is itself the
# answer: a value here means this sweep was taken at a commanded rate that was
# held, not at the rate the part came up at.
#
# WHY A TABLE NEEDS IT. On images before the runtime path moved the voltage,
# a commanded rung kept the scale boot set, so its die temperature and power
# were those of a part provisioned for 480 while its timing was that of 32.
# Images since then report the scale itself; see RUN_VOS. Either way, without
# this line the temperature section of one rung file could disagree with
# another's for a reason the file does not contain.
RUN_BOOT_MHZ = None

# THE VOLTAGE SCALE THE PART REPORTED AT THE START OF THE RUN, from `clk`.
#
# Since the scale moves with the clock, it is a fact about the run rather
# than about the tool, and the voltage-scale row says what the part said.
# A dict of `clk_vos`, `clk_vos_boot`, `clk_d3cr` and `clk_pwrcr` as text,
# or None for an image that does not report them. Every such image predates
# the firmware's first regulator write, so for those the row keeps the
# 2026-12-06 measurement: scale 0 at every rate.
RUN_VOS = None

# The keys of RUN_VOS, in the order the row prints them.
VOS_KEYS = ("clk_vos", "clk_vos_boot", "clk_d3cr", "clk_pwrcr")


def parse_vos(reply_text):
    """The scale fields out of a `clk` reply, or None if any is missing.

    ALL FOUR OR NONE. A row that printed the decoded scale without the two
    registers it came from would ask the reader to trust the decoding, and
    the decoding is the part that is easy to get wrong on this line: scale 0
    and scale 1 share a field value.
    """
    got = {}
    for line in reply_text.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] in VOS_KEYS:
            got[parts[0]] = parts[1]
    if all(k in got for k in VOS_KEYS):
        return got
    return None


def core_mhz(rows, fallback=None):
    """The coprocessor core clock these rows were taken at, or None.

    REFUSED RATHER THAN GUESSED when the rows disagree. Two core clocks in
    one file would make every per-rung name and every comparison in it wrong,
    and the only way that happens is a sweep that spanned a reflash - which
    is a thing worth stopping rather than naming.

    -1 IS THE ABSENCE OF A READING, NOT A SECOND CLOCK, and this filtered on
    truthiness until 2026-12-04. The board writes `co_cpu_hz=-1` when the
    coprocessor did not answer within the window - `read_int_opt` in
    tools/board/linktable_board.py - and -1 is truthy, so a rung where some
    points answered and some did not produced a set of two and was refused. The
    24 MHz and 16 MHz rungs both resolved to measured_unknown-clock.md that
    way and the second overwrote the first, while their 12 rows went into
    sweep_log.csv with an empty core clock and no way to attribute them. The
    Conditions table had the rule right in the same file, filtering `> 0`,
    which is why one run's table read 16 MHz while its own filename said the
    clock was unknown.
    """
    seen = {r["co_cpu_hz"] for r in rows if r.get("co_cpu_hz", -1) > 0}
    if len(seen) > 1:
        # Two clocks in one file: refused, as above.
        return None
    if not seen:
        # NOTHING ANSWERED UNDER LOAD, so fall back to the reading taken over
        # an idle link at the start of the run. A rung that carries traffic
        # badly enough to lose every verb reply is exactly the rung whose
        # rows most need attributing.
        if fallback is None:
            fallback = RUN_CORE_MHZ
        return fallback
    got = round(seen.pop() / 1e6)
    want = fallback if fallback is not None else RUN_CORE_MHZ
    if want is not None and got != want:
        # THE TWO READINGS DISAGREE, which means the part was reflashed under
        # the run. Named for neither, the same as two clocks among the rows.
        return None
    return got


def results_path(given, rows):
    """Where the markdown goes: one file per core clock.

    WHY NOT ONE FILE. It is rewritten on every run, so a nine-rung sweep
    would leave one table and eight lost ones. Naming it for the rung means
    the nine runs sit beside each other and can be read as a series, which is
    the whole point of sweeping the clock.
    """
    if given:
        return given
    mhz = core_mhz(rows)
    if mhz is None:
        # Named for what is known rather than for a guess, so a file like
        # this is obviously a run whose clock could not be established.
        return "measured_unknown-clock.md"
    return "measured_%dMHz.md" % mhz


# ===========================================================================
# THE APPENDING RECORD.
# ===========================================================================
#
# WHY A SECOND OUTPUT AT ALL. The markdown is one run, rewritten, and it is
# for reading. This is every run, appended, and it is for comparing - across
# clocks, across lengths, across firmware versions, across days. Nine rungs
# by five lengths by six clocks is 270 points that no amount of reading
# nine markdown files will plot.
#
# IT NEVER REWRITES AND NEVER REFUSES. The markdown file protects itself
# against a two-point smoke test replacing a thirty-point reference table;
# that protection cannot apply here, because the whole value is that
# everything lands. A short run adds three rows and takes nothing away.
#
# THE COLUMN LIST IS FIXED AND ORDERED, and that is what makes an appending
# file usable: a column added in the middle later would silently shift every
# earlier row's meaning. New fields go on the END, and a reader that does not
# know them ignores them. The header is written only when the file is new, so
# an existing file keeps the column order it was started with - and if that
# order no longer matches, the mismatch is reported rather than papered over.
# How much of the image digest a sweep row carries. SIXTEEN, and the reason
# twelve is not an option is beside the `image_sha_tail` column below: twelve
# hex characters are a bare MAC's shape and the secrets gate refuses them.
# One definition, so the width cannot drift between the writer, the row
# builder and the selftest that asserts it.
SHA_TAIL = 16

CSV_COLUMNS = [
    # When, and which run. The stamp is local time with the offset in it, so
    # a row can be placed against a bench note without knowing which machine
    # wrote it; the run id groups the rows of one sweep.
    "stamp", "run_id",
    # WHICH IMAGE TOOK THE MEASUREMENT. Added 2026-12-02, after the first
    # file had grown to 360 rows in which nothing identified the firmware: a
    # rung swept before a transport fix and the same rung swept after it sat
    # under identical column values, separable only by their timestamps and
    # only by someone who remembered when the fix landed. A reader comparing
    # two rungs would have compared two firmwares without being told.
    #
    # `fw` is the version the running image reports of itself over the link.
    #
    # `image_sha_tail` IS THE LAST SIXTEEN HEX OF THE DIGEST, NOT THE WHOLE
    # ONE, changed 2026-12-06. It still separates two builds carrying the
    # SAME version - the case the version field cannot cover, and the one this
    # bench creates deliberately by not bumping the number per diagnostic
    # build - and that is the only job it has.
    #
    # WHY IT IS NOT THE FULL DIGEST ANY MORE. The columns a reader analyzes
    # are `core_mhz` and the per-rung `measured_<N>MHz.md` tables; the digest
    # is provenance, and sixty-four characters of it in every row of a
    # nine-rung sweep is a column nothing reads at full width.
    #
    # SIXTEEN HEX, AND TWELVE WAS TRIED FIRST AND REFUSED. The secrets gate
    # blocked the commit: twelve hex characters are byte-identical in shape
    # to a bare MAC address, and it listed every row as one. That rule was
    # narrowed once already to excuse a `git describe` SHA, which it can do
    # because `-g` anchors it - a bare digest tail offers no such anchor, so
    # the gate was right and the width was wrong. Sixteen is not a MAC shape,
    # and it is the width this bench already quotes digest heads at.
    #
    # THE TAIL RATHER THAN THE HEAD. `m7load.py` prints the leading sixteen
    # when it flashes and `docs/MEASURED.md` records images by their first
    # sixteen, so a head-truncated column would compare equal to both of
    # those - and a reader joining this file to either would match rows to an
    # image on a prefix neither source meant as an identity. A tail shares no
    # characters with them.
    "fw", "image_sha_tail",  # SHA_TAIL characters; see below the list
    # What was under test.
    "core_mhz", "exchange_bytes", "wire_bytes", "burst", "clock_req_hz",
    # What it did. `us_per_exchange` is the wall time one exchange cost;
    # the two rates are the wire and the payload, which differ by the
    # subframe headers and are both reported because the gap is the
    # measurement.
    "us_per_exchange", "wire_bytes_per_s", "payload_bytes_per_s",
    "writes", "transfers", "wall_s",
    # Whether it was CORRECT, which no rate means anything without.
    "crc_checked", "crc_errors", "reverts", "ctl_errors", "ctl_timeouts",
    "co_exchanges", "co_iters", "co_dropped", "co_empty",
    # BOTH DIES, start and end of the point. A rate taken while a part was
    # climbing toward a throttle is a different measurement from the same
    # rate at a steady temperature, and only these four say which it was.
    "lin_temp_c", "lin_temp0_c", "co_temp_c", "co_temp0_c",
    # Where the coprocessor's time went, per exchange.
    "co_isr_us", "co_thread_us", "co_consume_us", "co_build_us",
    "co_feed_bytes", "co_feed_frames",
    # HOW MUCH OF THE POINT WAS WAITING FOR THE COPROCESSOR. Added
    # 2026-12-03, measured at nearly every send under load, so a rate here is
    # partly the far end's readiness and not only the wire and the burst
    # structure. Every row written before this column existed mixes the two
    # with no way to separate them after the fact.
    "flow_pause",
    # WHETHER THE POINT RAN FOR THE TIME IT WAS ASKED FOR. `deadline` is the
    # intended ending. `cap` means the write count ended it first, so the
    # window was short and the row averages less than the others - the
    # condition that made three runs of the 256-byte point weak samples while
    # every row they produced looked like every other row.
    "window_end", "write_cap",
    # And what the length did under the point: a group that fell back to the
    # fallback length is a group whose later rows are at another length.
    "size_after",
]


def boot_mhz_of(report):
    """The rate the running image BOOTED at, in megahertz, or None.

    Read out of the identity announcement's `boot clock` field, which the
    emitter writes only when the rate in force differs from the booted one
    (`shared/whoami_app.c`). So None means "this part is running at the rate
    it came up at", which is a fact rather than a failed read, and a number
    means the rung was commanded and held.

    THE UNIT IS IN THE TEXT AND IS NOT ASSUMED. `format_hz` emits `480 MHz`
    for a whole number of megahertz, `7.500 MHz` when the thousands divide
    and `63999999 Hz` when they do not - three forms, and reading the leading
    integer of the third as megahertz would report a 64 MHz part as running
    at sixty-four million megahertz. Anything else, `unreported` included,
    returns None rather than a guess.
    """
    if report is None:
        return None
    try:
        raw = report.get("boot clock", None)
    except AttributeError:
        return None
    if not raw:
        return None
    m = re.match(r"^\s*(\d+(?:\.\d+)?)\s*(MHz|kHz|Hz)\s*$", str(raw))
    if m is None:
        return None
    scale = {"MHz": 1.0, "kHz": 1e-3, "Hz": 1e-6}[m.group(2)]
    return float(m.group(1)) * scale


def run_identity(board, client, m7load):
    """Which image is taking this sweep: its version and its digest.

    GATHERED ONCE PER RUN, not per point, because it cannot change under a
    sweep - the board is not reflashed mid-run, and a column that could
    disagree between two rows of one run would be describing something this
    does not measure.

    AND EACH HALF IS LEFT EMPTY RATHER THAN GUESSED. A sweep whose digest
    could not be read is still a sweep worth keeping; writing a placeholder
    where the journal said nothing would put a value in the one column whose
    whole job is to say which build produced the row.
    """
    # Both keys: `image_sha256` is the whole digest, kept because the on-trial
    # message and the identity line quote its head the way every other tool
    # on this bench does. `image_sha_tail` is the sixteen hex that go in the
    # row - see the column list for why it is the tail.
    ident = {"fw": "", "image_sha256": "", "image_sha_tail": "",
             "boot_mhz": None}

    # THE VERSION COMES FROM THE RUNNING IMAGE, over the link, rather than
    # from the build directory on this machine. What was compiled here and
    # what is executing there are different claims, and the second is the one
    # the row is about.
    try:
        report = client.whoami()
        appid = (report or {}).get("appid", "")
        # `fw <version>` is last in the appid by the emitter's own design, so
        # the final whitespace-separated field is the version whether or not
        # a unit number was present.
        if appid:
            ident["fw"] = appid.split()[-1]
        # AND WHETHER THE RUNG WAS COMMANDED. The emitter writes `boot clock`
        # only on a part whose rate has been changed since it came up, so the
        # field's presence is the fact and its absence is not a failure to
        # read it. See RUN_BOOT_MHZ for what the distinction costs a table.
        ident["boot_mhz"] = boot_mhz_of(report)
    except Exception as exc:                      # noqa: BLE001
        print("  the running image did not report its version (%s); the "
              "column is left empty" % exc)

    # THE DIGEST COMES FROM THE BOARD'S JOURNAL, which is what the staging
    # path writes when an image is confirmed. `pending` wins when both are
    # present: that is an image on trial, and an image on trial is the one
    # executing.
    try:
        lay = board.layout()
        pending = board.read_json(lay.pending) or {}
        current = board.read_json(lay.current) or {}
        digest = pending.get("sha256") or current.get("sha256") or ""
        ident["image_sha256"] = digest
        # Left empty rather than padded when the journal said nothing, for
        # the reason the docstring gives about this column's whole job.
        ident["image_sha_tail"] = digest[-SHA_TAIL:] if digest else ""
        if digest and pending.get("sha256"):
            print("  the running image is ON TRIAL, digest %s"
                  % digest[:16])
    except Exception as exc:                      # noqa: BLE001
        print("  the board's journal did not give a digest (%s); the column "
              "is left empty" % exc)

    print("  this run is firmware %s, image %s"
          % (ident["fw"] or "(unreported)",
             (ident["image_sha256"][:16] + "...")
             if ident["image_sha256"] else "(unknown)"))
    return ident


def csv_row(row, run_id, mhz, stamp, ident=None):
    size = row.get("size", 0)
    wire = size + WIRE_EXTRA
    wall = row.get("wall_s", 0.0) or 0.0
    xfers = row.get("transfers", 0) or 0
    us_per = (wall * 1e6 / xfers) if xfers else 0.0
    ident = ident or {}
    out = {
        "stamp": stamp,
        "run_id": run_id,
        "fw": ident.get("fw", ""),
        # The tail, and derived here from the whole digest when only that was
        # supplied - so a caller that passes the full one still writes a
        # correct row rather than an empty column.
        "image_sha_tail": (ident.get("image_sha_tail")
                           or ident.get("image_sha256", "")[-SHA_TAIL:]),
        "core_mhz": mhz if mhz is not None else "",
        "exchange_bytes": size,
        "wire_bytes": wire,
        "burst": transfer_burst(size),
        "clock_req_hz": row.get("hz", ""),
        "us_per_exchange": "%.3f" % us_per,
        "wire_bytes_per_s": ("%.1f" % (row["wire_bytes"] / wall)
                             if wall else ""),
        "payload_bytes_per_s": ("%.1f" % (row["payload_bytes"] / wall)
                                if wall else ""),
        "wall_s": "%.6f" % wall,
    }
    for name, key in (("writes", "writes"), ("transfers", "transfers"),
                      ("crc_checked", "crc_checked"),
                      ("crc_errors", "crc_errors"),
                      ("reverts", "reverts"),
                      ("ctl_errors", "ctl_errors"),
                      ("ctl_timeouts", "ctl_timeouts"),
                      ("co_exchanges", "co_exchanges"),
                      ("co_iters", "co_iters"),
                      ("co_dropped", "co_dropped"),
                      ("co_empty", "co_overruns"),
                      ("co_isr_us", "co_isr_us"),
                      ("co_thread_us", "co_thread_us"),
                      ("co_consume_us", "co_consume_us"),
                      ("co_build_us", "co_build_us"),
                      ("co_feed_bytes", "co_feed_bytes"),
                      ("co_feed_frames", "co_feed_frames"),
                      ("flow_pause", "flow_pause"),
                      ("window_end", "window_end"),
                      ("write_cap", "write_cap"),
                      ("size_after", "size_after")):
        v = row.get(key)
        # A SENTINEL IS NOT A MEASUREMENT. The board reports -1 for a field
        # the coprocessor did not answer; writing that into a column of
        # counts would be read as a count.
        out[name] = "" if v is None or v == -1 else v
    for name in ("lin_temp_c", "lin_temp0_c", "co_temp_c", "co_temp0_c"):
        v = row.get(name)
        out[name] = "" if v is None else "%.3f" % v
    return out


def write_csv(path, rows, ident=None):
    import csv as _csv

    stamp = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    mhz = core_mhz(rows)
    run_id = "%s-%s" % (time.strftime("%Y%m%d-%H%M%S"),
                        ("%dMHz" % mhz) if mhz is not None else "unknown")

    existing = None
    if os.path.exists(path) and os.path.getsize(path) > 0:
        with open(path, "r", encoding="utf-8", newline="") as fh:
            existing = next(_csv.reader(fh), None)

    if existing is not None and existing != CSV_COLUMNS:
        # SAID RATHER THAN SILENTLY FIXED. Appending rows in a new order
        # under an old header produces a file whose columns mean two
        # different things depending on how far down you read, and nothing
        # in it would say so.
        print("  THE CSV AT %s HAS A DIFFERENT COLUMN ORDER" % path)
        print("  it has %d columns and this run writes %d; the rows were "
              "NOT appended." % (len(existing), len(CSV_COLUMNS)))
        print("  Move that file aside to start a new one, or append to it "
              "with --csv <other path>.")
        return

    new = existing is None
    with open(path, "a", encoding="utf-8", newline="") as fh:
        # LINE FEED, NOT THE MODULE'S DEFAULT. Python's csv writer ends every
        # row with a carriage return and a line feed, which is what the
        # format specifies - but this file is tracked in a tree that is line
        # feed only, so the normalizer rewrites it and the NEXT append puts
        # carriage returns back. A file alternating between the two is one
        # whose later rows a strict reader drops, and nothing would say so.
        w = _csv.DictWriter(fh, fieldnames=CSV_COLUMNS,
                            extrasaction="ignore", lineterminator="\n")
        if new:
            w.writeheader()
        for r in sorted(rows, key=lambda r: (r.get("size", 0),
                                             r.get("hz", 0))):
            w.writerow(csv_row(r, run_id, mhz, stamp, ident))

    print("  %d row(s) appended to %s%s"
          % (len(rows), path, " (new file)" if new else ""))


def md_grid(fh, rows, sizes, clocks, key, fmt, absent="n/a", unit=None,
            measured=None):
    """One markdown table: lengths down, requested clocks across.

    `unit` NAMES WHAT THE CELLS ARE AND GOES IN THE TABLE, not above it.
    Several of these tables used to be a header row of clock rates and a grid
    of bare integers, with the unit in the section's prose and the method only
    in this file. The document is read on another machine, months later, by
    someone who does not have this source open - and microseconds per
    exchange against microseconds per byte differ by three orders of
    magnitude while looking identical in a grid of integers. A unit sitting
    in the corner cell cannot be separated from the numbers it governs by
    scrolling.

    `measured` says what was counted, over what window, and by which end,
    because two figures in the same unit are still not comparable until that
    is known.
    """
    if measured:
        fh.write("*Measured as:* %s\n\n" % measured)
    by = {(r["size"], r["hz"]): r for r in rows}
    stub = "exchange bytes"
    if unit:
        stub = "exchange bytes \\ %s" % unit
    fh.write("| " + stub + " | " +
             " | ".join(NOMINAL.get(c, str(c)) + " MHz" for c in clocks) +
             " |\n")
    fh.write("|---:|" + "---:|" * len(clocks) + "\n")
    for size in sizes:
        cells = []
        for hz in clocks:
            r = by.get((size, hz))
            if r is None or "aborted" in r or r.get(key) is None:
                cells.append(absent)
            else:
                cells.append(fmt % r[key])
        fh.write("| %d | %s |\n" % (size, " | ".join(cells)))
    fh.write("\n")


def prior_points(path):
    """How many points the results file already at `path` describes.

    None if there is no file or its header cannot be read, which is treated
    as nothing to protect rather than as an error.
    """
    try:
        with open(path, encoding="utf-8") as fh:
            text = fh.read(4096)
    except OSError:
        return None
    m = re.search(r"(\d+) points over", text)
    return int(m.group(1)) if m else None


def write_results(path, rows, sizes, clocks, force=False):
    """Rewrite the markdown summary. Replaced, never appended.

    WHY REWRITTEN. This file answers "what is the link doing now", so a
    growing file of past runs would make the reader work out which tables
    belong together. The history lives in docs/MEASURED.md, where each entry
    says what changed and why; this one is a snapshot and says so at the top.
    """
    sizes = [s for s in sizes if any(r["size"] == s for r in rows)]
    good = [r for r in rows if "aborted" not in r and r.get("transfers")]
    if not good:
        print("  no point produced a transfer, so %s was left alone" % path)
        return

    def seen(key):
        return [r[key] for r in good if r.get(key) is not None]

    lin = seen("lin_temp_c")
    co = seen("co_temp_c")
    hz_set = sorted({r["hz"] for r in good})

    # THE COPROCESSOR'S CORE CLOCK, as the SET of values seen rather than
    # one of them. Collecting a set is what makes a second value visible
    # instead of whichever row happened to be read last silently standing for
    # all of them. A -1 is the board reporting that it could not read the
    # field.
    #
    # IT WAS A BUILD-TIME PROPERTY UNTIL 2026-12-06 and this comment said so,
    # which is why the set was described as something that could only ever
    # hold one value. The rate is commandable at runtime now, so a sweep CAN
    # span two of them - a rung that returns to the booted rate mid-run
    # because a trial deadline expired would do exactly that - and the set
    # catching it is no longer a guard against an assumption being wrong but
    # against a thing that happens.
    cpu_set = sorted({r["co_cpu_hz"] for r in good
                      if r.get("co_cpu_hz", -1) > 0})

    # A SHORT RUN DOES NOT REPLACE A LONGER ONE unless it is told to.
    #
    # This file is a snapshot, rewritten whole, which is the right shape for
    # answering "what is the link doing now" and the wrong shape for the way
    # it gets used: a one-cell check after a firmware change is a run too,
    # and it replaces the table. On 2026-12-01 a two-point verification of
    # the receive-buffer fix overwrote the thirty-point reference sweep, and
    # the only way back was to run the sweep again - about six minutes of
    # bench time, and it would have been the whole afternoon if the board
    # had since been reflashed with something else.
    #
    # The point count is read back out of the file rather than remembered
    # anywhere, so the comparison is against what is actually there.
    prior = prior_points(path)
    if prior is not None and prior > len(good) and not force:
        print("  %s already describes a %d-point sweep and this run "
              "produced %d, so it was LEFT ALONE." % (path, prior, len(good)))
        print("  Pass --force-results to replace it anyway, or "
              "--no-results for a run that was never meant to.")
        return

    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("# Link sweep results\n\n")
        fh.write("Generated by `tools/linktable.py`. **This file is "
                 "rewritten on every run** and describes one sweep only; "
                 "the history, with what changed between runs and why, is "
                 "in `docs/MEASURED.md`.\n\n")
        fh.write("Taken %s. %d points over %d exchange length(s) and %d "
                 "requested clock(s).\n\n"
                 % (time.strftime("%Y-%m-%d %H:%M"), len(good), len(sizes),
                    len(hz_set)))

        fh.write("## Conditions\n\n")
        fh.write("Every table below has lengths down the side in **bytes** "
                 "and the REQUESTED clock across the top in **megahertz**. "
                 "Requested, not measured: the controller's divider cannot "
                 "produce every rate, so the rate on the wire is at or "
                 "below the column heading. The corner cell of each table "
                 "names what its own cells are, and a `Measured as:` line "
                 "above it says what was counted and over what window.\n\n")
        fh.write("| | |\n|---|---|\n")
        fh.write("| exchange length, bytes | %s |\n"
                 % ", ".join(str(s) for s in sizes))
        fh.write("| timed window per point, seconds | %s |\n"
                 % ", ".join("%.2f" % w for w in
                             sorted({round(r["wall_s"], 2) for r in good
                                     if r.get("wall_s")})))
        # WHY THIS FILE'S WINDOW DIFFERS FROM THE NEXT RUNG'S, said here
        # rather than left to be read as an inconsistency between two
        # tables. Every cell in this file is derived from a COUNT, and a
        # slow core services proportionally fewer exchanges in the same
        # wall time, so an equal window would measure the slow rungs less
        # precisely than the fast ones - at the end of the ladder where the
        # boundary actually is. See dwell_seconds.
        fh.write("| why that window | %.1f seconds at %d MHz, scaled by the "
                 "core clock, so a point at any rung collects about the "
                 "same number of exchanges. The window is therefore LONGER "
                 "in a slow rung's file than in a fast one's, deliberately, "
                 "and the counts are what is being held comparable rather "
                 "than the time |\n"
                 % (SWEEP_REF_SECONDS, int(SWEEP_REF_MHZ)))
        # THE BURST IS A PROPERTY OF THE LENGTH, so it is reported beside the
        # lengths rather than left to be rediscovered. A table whose bursts
        # differ from row to row is not measuring the length alone, and
        # without this line nothing in the file says which kind it is.
        fh.write("| controller burst per length, length:bytes | %s |\n"
                 % ", ".join("%d:%d" % (s, transfer_burst(s)) for s in sizes))
        fh.write("| requested link clock, MHz | %s |\n"
                 % ", ".join(NOMINAL.get(h, str(h)) for h in hz_set))
        fh.write("| check field | on; every cell below carries its error "
                 "count |\n")
        if cpu_set:
            fh.write("| coprocessor core clock, MHz | %s |\n"
                     % ", ".join("%.4g" % (c / 1e6) for c in cpu_set))
        else:
            fh.write("| coprocessor core clock | not reported by this "
                     "image |\n")
        # HOW THAT CLOCK WAS REACHED, on the runs where it is a question.
        # See RUN_BOOT_MHZ: the row appears only when the part booted at some
        # other rate, so a file without it was taken on an image running the
        # rung it came up at.
        if RUN_BOOT_MHZ is not None:
            # LOWER CASE ON `booted`, AND THAT IS NOT A STYLE CHOICE.
            # `tools/acrocheck.py` reads an all-capital word as an
            # abbreviation and refused the commit naming BOOTED, which is the
            # emphasis false positive that rule warns about. The row's own
            # label already carries the emphasis.
            fh.write("| how that clock was reached | commanded over the link "
                     "and held; this image booted at %.4g MHz. The runtime "
                     "path moves the loop's output divider and the flash wait "
                     "states, %s |\n"
                     % (RUN_BOOT_MHZ,
                        "and the voltage scale with them"
                        if RUN_VOS is not None else
                        "and nothing moves the voltage scale"))
        # THE SCALE AS THE PART REPORTED IT, on an image that reports it.
        # Written whether or not the rung was commanded, because a built rung
        # and a commanded one can now sit at different scales.
        if RUN_VOS is not None:
            fh.write("| voltage scale | scale %s, read off the running part "
                     "before the sweep; booted at scale %s. `PWR_D3CR` %s, "
                     "`SYSCFG_PWRCR` %s. Scale 0 is overdrive and 3 the "
                     "lowest voltage. Die temperature and power compare "
                     "only with runs at the same scale |\n"
                     % tuple(RUN_VOS[k] for k in VOS_KEYS))
        elif RUN_BOOT_MHZ is not None:
            # ONLY FOR AN IMAGE THAT DOES NOT REPORT ITS SCALE. Every such
            # image predates the firmware's first regulator write, which is
            # what keeps this measured row true for them.
            # AND THE SCALE IS THE SAME EITHER WAY, which is the line that
            # keeps a reader from discounting this table against a natively
            # built rung's. Measured 2026-12-06 rather than reasoned: the two
            # registers read identically at 480 MHz and at a commanded 32.
            # THE REGISTER FIELD NAMES STAY IN CODE SPANS. They are
            # identifiers, which `acronyms.md` exempts, and the exemption is
            # the code span - bare `VOS`, `VOSRDY` and `ODEN` are three more
            # terms the glossary would have to carry.
            fh.write("| voltage scale | scale 0, overdrive, at this rung AND "
                     "at the boot rate - `PWR_D3CR` `VOS` `0b11` with "
                     "`VOSRDY` set, `SYSCFG_PWRCR` `ODEN` 1, read off the "
                     "running part at "
                     "both rates. Zephyr pins the top scale at boot whatever "
                     "the built rate and this firmware writes the regulator "
                     "nowhere, so a natively built rung sits here too and "
                     "EVERY column below, die temperature included, is "
                     "comparable across the two. What it is not comparable "
                     "with is a part whose scale tracks its clock, which no "
                     "image on this board does yet |\n")
        if lin:
            fh.write("| application processor die, range over the run, C | "
                     "%.1f to %.1f |\n" % (min(lin), max(lin)))
            fh.write("| its throttle trip points, C | 95 and 105, so "
                     "%.0f of margin |\n" % (95.0 - max(lin)))
        if co:
            fh.write("| coprocessor die, range over the run, C | %.1f to "
                     "%.1f |\n" % (min(co), max(co)))
        fh.write("\n")

        fh.write("## Clock: microseconds per exchange\n\n")
        fh.write("What one exchange costs end to end, which is set by the "
                 "wire and the controller rather than by either "
                 "processor.\n\n")
        md_grid(fh, rows, sizes, clocks, "us_per_xfer", "%.0f",
                unit="microseconds per exchange",
                measured="wall time of the timed window on the application "
                         "processor, divided by the transfers the driver "
                         "counted in that same window (`t_trx_n`). Includes "
                         "the wire, the controller's per-transfer cost, and "
                         "any pause waiting for the coprocessor to be "
                         "ready.")

        # THE CHECK FIELD IS INSIDE THE LENGTH SINCE 2026-12-04, so the
        # transferred length IS the exchange length. This prose said "plus
        # the two check bytes" until 2026-12-05, which contradicted the note
        # on SIZES at the top of this file and put a wrong sentence into
        # every measured_<N>MHz.md it wrote.
        fh.write("## Clock: wire megabytes a second\n\n")
        fh.write("Every byte the controller clocked, which is the exchange "
                 "length - the check field is the last word inside it, not "
                 "two bytes past it.\n\n")
        md_grid(fh, rows, sizes, clocks, "wire_mbs", "%.3f",
                unit="megabytes per second, 10^6 bytes",
                measured="transfers in the window times the transferred "
                         "length, divided by the window's wall time. The "
                         "transferred length is the exchange length, which "
                         "carries the four-byte check word in its last "
                         "word, so this is every byte the controller "
                         "clocked rather than every byte delivered.")

        fh.write("## Processor idle: application processor\n\n")
        fh.write("Percent of ONE of the four Cortex-A53 cores left idle by "
                 "the link. The transfer is synchronous in the writing "
                 "thread, so that thread's processor time is the link's "
                 "cost.\n\n")
        for r in rows:
            if r.get("lin_pct") is not None:
                r["lin_idle"] = 100.0 - r["lin_pct"]
        md_grid(fh, rows, sizes, clocks, "lin_idle", "%.1f",
                unit="percent of one core left idle",
                measured="100 less the writing thread's own processor time "
                         "(`time.process_time_ns`) over the window's wall "
                         "time. One core, not the four: the figure is that "
                         "thread's cost, and time asleep waiting for the "
                         "controller's memory access is not counted as "
                         "work.")

        fh.write("## Processor idle: coprocessor\n\n")
        fh.write("Percent of the Cortex-M7 left idle by the link: its "
                 "exchange thread, over the exchanges it serviced.\n\n")
        # ==============================================================
        # AN IDLE FRACTION CANNOT BE NEGATIVE, AND ONE WAS PUBLISHED.
        # ==============================================================
        #
        # measured_16MHz.md carried -129.5 percent idle at a 12.5 MHz bus on
        # 2026-12-04. `co_pct` is the coprocessor's busy microseconds per
        # exchange IT serviced, over the controller's microseconds per
        # transfer - and on a rung failing most of its exchanges those two
        # count different populations. The coprocessor completes few while
        # the controller clocks many, so the numerator is inflated by that
        # ratio and the quotient passes 100.
        #
        # FLOORED AT ZERO AND THE POINTS NAMED, rather than either published
        # as a negative or dropped to `n/a`. Zero is not a guess: a core
        # whose busy time per serviced exchange meets or exceeds the
        # controller's exchange period has no idle time left, and that much
        # the figure does establish. What it does NOT establish is how far
        # past 100 the load really is, so the excess is reported as its own
        # number under the table instead of being folded into the grid. An
        # `n/a` is what the unanswered verb already writes into this column
        # at the two slowest rungs, so a reader would take this cell for a
        # question nobody asked rather than a core with no headroom left.
        oversubscribed = []
        for r in rows:
            if r.get("co_pct") is None:
                continue
            idle = 100.0 - r["co_pct"]
            if idle < 0.0:
                oversubscribed.append((r["size"], r["hz"], r["co_pct"]))
                idle = 0.0
            r["co_idle"] = idle
        md_grid(fh, rows, sizes, clocks, "co_idle", "%.1f",
                unit="percent of the core left idle",
                measured="100 less the coprocessor's own exchange-thread "
                         "microseconds, reported by its `wire` verb either "
                         "side of the window and divided by the exchanges "
                         "IT counted in between. Divided by its own exchange "
                         "count rather than by the window, because the two "
                         "verb round trips widen the window by a varying "
                         "amount that a percentage would hide.")

        if oversubscribed:
            fh.write("**A `0.0` above is a core with no idle time left, not "
                     "a core doing nothing.** At %d point(s) the "
                     "coprocessor's busy time per exchange it serviced met "
                     "or exceeded the controller's exchange period, which "
                     "means it was completing fewer exchanges than the "
                     "controller clocked. The computed load, which is what "
                     "the excess over 100 is worth rather than a reading of "
                     "the core:\n\n" % len(oversubscribed))
            for size, hz, pct in oversubscribed:
                fh.write("- %d bytes at %s MHz: %.1f%% computed load\n"
                         % (size, NOMINAL.get(hz, str(hz)), pct))
            fh.write("\n")

        fh.write("## Packet size: payload a second through the byte pipe\n\n")
        fh.write("One write now fills the exchange, so this should track "
                 "the wire rate at every length rather than falling away "
                 "above 1024 bytes. **A table where it does fall away is a "
                 "table taken before 2026-12-02**, when the byte pipe "
                 "clamped a write to 1024 bytes whatever the exchange "
                 "length and the rest of the wire was padding - those "
                 "figures measure how well the per-exchange overhead "
                 "amortizes, not what the link carries.\n\n")
        md_grid(fh, rows, sizes, clocks, "payload_mbs", "%.3f",
                unit="megabytes per second, 10^6 bytes",
                measured="writes completed in the window times the bytes "
                         "each write carried, divided by the window's wall "
                         "time. Payload offered to the byte pipe by this "
                         "end, so it excludes the four-byte exchange header "
                         "and every subframe header, and it is what a "
                         "reader would receive rather than what was "
                         "clocked.")

        fh.write("## Packet size: exchanges the coprocessor dropped\n\n")
        fh.write("Percent of completed exchanges whose receive buffer was "
                 "overwritten before anything read it. The bytes were "
                 "clocked and passed their check; nothing received them. "
                 "**This column decides whether the rates above are "
                 "deliverable.**\n\n")
        md_grid(fh, rows, sizes, clocks, "co_drop_pct", "%.0f",
                unit="percent of the coprocessor's own exchanges",
                measured="the coprocessor's `rx_dropped` delta over the "
                         "window, divided by the exchanges it counted in the "
                         "same window, both read from its `wire` verb. "
                         "Counted at the receiving end, which is the only "
                         "end that can know.")

        fh.write("## Die temperature at the end of each measurement\n\n")
        fh.write("Degrees Celsius, sampled when each point finished. It is "
                 "not expected to vary much across a sweep; it is here as "
                 "evidence of what the clocks cost in power, and because a "
                 "throttling processor and a slow one cannot be told apart "
                 "from timing alone.\n\n")
        fh.write("### Application processor\n\n")
        md_grid(fh, rows, sizes, clocks, "lin_temp_c", "%.1f",
                unit="degrees Celsius",
                measured="the i.MX thermal zone read once, after the point "
                         "finished. A single sample, not a mean over the "
                         "window.")
        fh.write("### Coprocessor\n\n")
        md_grid(fh, rows, sizes, clocks, "co_temp_c", "%.1f",
                unit="degrees Celsius",
                measured="the STM32 internal sensor, reported by the "
                         "coprocessor's own verb after the point finished. "
                         "Its absolute accuracy is poor without "
                         "calibration, so read changes across a sweep "
                         "rather than the value.")

        fh.write("## Check errors\n\n")
        fh.write("Out of the exchanges checked, per point. A rate without "
                 "an error count beside it is not a measurement of a "
                 "link.\n\n")
        fh.write("*Measured as:* `bad / checked`, both counts, not a rate - "
                 "the deltas of the driver's `crc_errors` and `crc_checked` "
                 "over the timed window. Counted on the application "
                 "processor, where the coprocessor's hardware check value "
                 "arrives and is compared against one computed from the "
                 "received bytes. A discarded exchange is counted here and "
                 "is not delivered.\n\n")
        by = {(r["size"], r["hz"]): r for r in rows}
        fh.write("| exchange bytes \\ bad / checked | " +
                 " | ".join(NOMINAL.get(c, str(c)) + " MHz" for c in clocks) +
                 " |\n")
        fh.write("|---:|" + "---:|" * len(clocks) + "\n")
        for size in sizes:
            cells = []
            for hz in clocks:
                r = by.get((size, hz))
                if r is None:
                    cells.append("n/a")
                elif "aborted" in r:
                    cells.append("no xfer")
                else:
                    cells.append("%d / %d" % (r.get("crc_errors", 0),
                                              r.get("crc_checked", 0)))
            fh.write("| %d | %s |\n" % (size, " | ".join(cells)))
        fh.write("\n")

        fh.write("`n/a` means the point was not measured; `no xfer` means "
                 "no transfer completed, so there is nothing to report.\n")

    print("  wrote %s" % path)


def grid(rows, sizes, clocks, key, fmt, width):
    """One table: sizes down, clocks across, blanks where nothing ran."""
    by = {(r["size"], r["hz"]): r for r in rows}
    head = "  %-7s" % "size"
    for hz in clocks:
        head += ("%" + str(width) + "s") % NOMINAL.get(hz, hz)
    print(head)
    for size in sizes:
        line = "  %-7d" % size
        for hz in clocks:
            row = by.get((size, hz))
            if row is None:
                cell = "-"
            elif "aborted" in row:
                cell = "x"
            elif row.get(key) is None:
                cell = "-"
            else:
                cell = fmt % row[key]
            line += ("%" + str(width) + "s") % cell
        print(line)


def report(rows, sizes, clocks):
    good = [r for r in rows if "aborted" not in r and r.get("transfers")]
    if not good:
        print("")
        print("no point produced a transfer, so there is no table to print")
        return

    sizes = [s for s in sizes if any(r["size"] == s for r in rows)]

    print("")
    print("=== microseconds per exchange, by requested clock in MHz")
    grid(rows, sizes, clocks, "us_per_xfer", "%.1f", 11)

    print("")
    print("=== wire megabytes a second, every byte the controller clocked")
    grid(rows, sizes, clocks, "wire_mbs", "%.3f", 11)

    print("")
    print("=== payload megabytes a second through the byte pipe, which")
    print("    clamps a write to 1024 bytes however long the exchange is")
    grid(rows, sizes, clocks, "payload_mbs", "%.3f", 11)

    print("")
    print("=== processor load, Linux side: percent of ONE Cortex-A53 core")
    print("    The transfer is synchronous in the writing thread, so that")
    print("    thread's processor time is the link's cost. The wait while the")
    print("    controller's direct memory access runs is sleep, and is")
    print("    correctly not counted.")
    grid(rows, sizes, clocks, "lin_pct", "%.1f", 11)

    print("")
    print("=== processor load, coprocessor: percent of the Cortex-M7")
    print("    Its exchange thread, over the window its own counters")
    print("    bracket. Elapsed time while servicing a completed exchange,")
    print("    so it includes any interrupt that preempted it. That core's")
    print("    cycle clock reads 64 MHz - this board runs no phase-locked")
    print("    loop - so these are percentages of 64 MHz rather than of the")
    print("    part's maximum.")
    grid(rows, sizes, clocks, "co_pct", "%.1f", 11)

    print("")
    print("=== percent of exchanges the coprocessor DROPPED unserviced")
    print("    One that completed while the previous was still unserviced")
    print("    has its receive buffer overwritten. The bytes were clocked;")
    print("    nothing read them. This is the column that decides whether")
    print("    the rates above are deliverable or only clocked.")
    grid(rows, sizes, clocks, "co_drop_pct", "%.1f", 11)

    print("")
    print("=== coprocessor microseconds per exchange it actually serviced,")
    print("    which is the cost to compare across rows")
    grid(rows, sizes, clocks, "co_us_per_serviced", "%.0f", 11)

    print("")
    print("=== the completion interrupt alone, mostly inside the figure above")
    grid(rows, sizes, clocks, "co_isr_pct", "%.1f", 11)

    print("")
    print("=== thread loop iterations per exchange. 1.0 means the figures")
    print("    above are a cost per exchange; above 1.0 they are not")
    grid(rows, sizes, clocks, "co_iters_per_xchg", "%.2f", 11)

    print("")
    print("=== microseconds per THREAD PASS, and where they go")
    print("    total")
    grid(rows, sizes, clocks, "co_us_per_iter", "%.0f", 11)
    print("    parsing what arrived")
    grid(rows, sizes, clocks, "co_consume_per_iter", "%.0f", 11)
    print("    building what goes back")
    grid(rows, sizes, clocks, "co_build_per_iter", "%.0f", 11)
    print("    everything else in the pass, which the brackets did not cover")
    grid(rows, sizes, clocks, "co_other_per_iter", "%.0f", 11)

    print("")
    print("=== inside parsing, as three parts that add up to it")
    print("    the superframe walk that reached the frame layer")
    grid(rows, sizes, clocks, "co_walk_per_iter", "%.0f", 11)
    print("    the frame layer itself, check field and all")
    grid(rows, sizes, clocks, "co_framer_per_iter", "%.0f", 11)
    print("    the verb dispatch, nested inside the frame layer")
    grid(rows, sizes, clocks, "co_verb_per_iter", "%.0f", 11)

    print("")
    print("=== what there was to do, per exchange")
    print("    payload bytes fed to the frame layer")
    grid(rows, sizes, clocks, "co_bytes_per_iter", "%.0f", 11)
    print("    frames delivered out of them")
    grid(rows, sizes, clocks, "co_frames_per_iter", "%.1f", 11)
    print("    and the frame layer's cost PER BYTE, in nanoseconds, which")
    print("    is the only figure that compares across lengths")
    grid(rows, sizes, clocks, "co_ns_per_feed_byte", "%.0f", 11)
    print("    parser entries per frame, where about two is the design")
    grid(rows, sizes, clocks, "co_parse_per_frame", "%.2f", 11)

    print("")
    print("=== whole-chip load across all four Cortex-A53 cores, for context")
    print("    From the kernel's own accounting, in ten-millisecond ticks,")
    print("    so this is coarse and includes everything else running.")
    grid(rows, sizes, clocks, "chip_pct", "%.1f", 11)

    print("")
    print("=== check errors, as a count of the exchanges checked")
    by = {(r["size"], r["hz"]): r for r in rows}
    head = "  %-7s" % "size"
    for hz in clocks:
        head += "%14s" % NOMINAL.get(hz, hz)
    print(head)
    for size in sizes:
        line = "  %-7d" % size
        for hz in clocks:
            row = by.get((size, hz))
            if row is None:
                cell = "-"
            elif "aborted" in row:
                cell = "aborted"
            else:
                cell = "%d/%d" % (row.get("crc_errors", 0),
                                  row.get("crc_checked", 0))
            line += "%14s" % cell
        print(line)

    print("")
    print("=== separating the wire from the cost this side charges per byte")
    print("    At one length, time against one-over-clock is a straight line:")
    print("    the slope is the bits actually clocked and the intercept is")
    print("    everything that does not depend on the clock. That intercept")
    print("    is the largest unexplained cost on this link: measured on THIS")
    print("    end as wall time over transfers, it is not the processor")
    print("    copying bytes and it is not cache maintenance. One axis alone")
    print("    cannot reach it.")
    print("")
    print("  %-8s %-7s %-16s %-16s %s"
          % ("size", "points", "bits clocked", "expected", "clock-free us"))
    intercepts = []
    for size in sizes:
        pts = []
        for r in good:
            if r["size"] != size or r.get("crc_errors"):
                continue
            mhz = r["hz"] / 1e6
            if mhz <= 0:
                continue
            pts.append((1.0 / mhz, r["us_per_xfer"]))
        f = fit(pts)
        if f is None:
            print("  %-8d %-7d %-16s %-16s %s"
                  % (size, len(pts), "-", "%d" % ((size + 2) * 8), "-"))
            continue
        bits = f["slope_us_per_byte"]
        print("  %-8d %-7d %-16.0f %-16d %-.1f"
              % (size, f["n"], bits, (size + 2) * 8, f["fixed_us"]))
        intercepts.append((float(size), f["fixed_us"]))

    if len(intercepts) >= 3:
        g = fit(intercepts)
        if g is not None:
            print("")
            print("  Across lengths, that clock-free cost is %.3f us a byte"
                  % g["slope_us_per_byte"])
            print("  plus %.1f us charged whatever the length, from %d "
                  "length(s)." % (g["fixed_us"], g["n"]))
            print("  The per-byte part is work on this side, not time on the")
            print("  wire: it is already counted out of the wire term above.")

    print("")
    print("=== the rate that actually ran, fitted across sizes at each clock")
    print("    slope is one over the bit rate; intercept is the cost charged")
    print("    whatever the length. Only points with no check error are used,")
    print("    because a corrupt exchange still takes time and would pull the")
    print("    line it is fitted into.")
    print("")
    print("  %-10s %-7s %-14s %-14s %s"
          % ("requested", "points", "measured Mbit/s", "fixed us", "note"))
    for hz in clocks:
        pts = [(r["bytes_per_xfer"], r["us_per_xfer"]) for r in good
               if r["hz"] == hz and not r.get("crc_errors")]
        f = fit(pts)
        if f is None:
            clean = len(pts)
            note = ("%d clean point(s), too few to fit" % clean) if clean \
                else "no clean point"
            print("  %-10s %-7d %-14s %-14s %s"
                  % (NOMINAL.get(hz, hz), clean, "-", "-", note))
            continue
        asked = hz / 1e6
        print("  %-10s %-7d %-14.2f %-14.1f %s"
              % (NOMINAL.get(hz, hz), f["n"], f["mbits"], f["fixed_us"],
                 "requested %.2f MHz" % asked))


if __name__ == "__main__":
    sys.exit(main())
