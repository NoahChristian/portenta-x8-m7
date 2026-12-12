#!/usr/bin/env python3
"""Measure one exchange length across several link clocks. Runs on the board.

SPDX-License-Identifier: MIT

    sudo python3 linktable_board.py --size 1024 --clocks 6300000,25000000

Pushed and run by tools/linktable.py, which is what establishes the exchange
length on both ends first. This script changes the clock, which needs no
agreement, and never changes the length, which does.

WHY THE CLOCK IS SAFE TO SWEEP HERE AND THE LENGTH IS NOT. The coprocessor is
the peripheral: it shifts on whatever clock arrives, so a clock change is one
register on this side. The length is armed on both ends independently, so
changing it needs a verb over the byte pipe, and that pipe needs a working
link - which is the thing a bad clock takes away. So the host drives length
and this drives clock.

WHAT IT MEASURES, AND THE TWO FIGURES ARE DIFFERENT ON PURPOSE.

  wire bytes      every byte the controller clocked, which is the exchange
                  length plus the two check bytes, times the transfers. This
                  is the link's rate.
  payload bytes   what the byte pipe actually carried.

THE GAP BETWEEN THEM USED TO BE ENORMOUS AND IS NOW FOUR BYTES PER SUBFRAME.
This note said the byte pipe "clamps a single write to 1024 bytes
(X8H7_UI_DATA_MAX)", so that above a 1024-byte exchange the rest of the wire
was padding - true when it was written and false since patch 0016, which
raised the clamp to the protocol's own ceiling and splits one write across as
many subframes as it needs. What remains is the subframe headers and the one
byte the enqueue's strict bound leaves over, so payload is now within a
fraction of a percent of the region at every length. A reader comparing a new
table against an old one is comparing capacity against overhead amortization.

CLOCKS ARE SWEPT FROM SLOW TO FAST, which is not a style choice. A clock the
link cannot carry makes every exchange fail the check, and eight consecutive
failures drive both ends to the 256-byte fallback - which silently changes
what the remaining points at this length would be measuring. Slow first means
the good points are already taken when that happens, and the length is
checked after every point so the first one it happens to is reported as the
last row rather than as a number.

THE REQUESTED CLOCK IS NOT NECESSARILY THE CLOCK. The controller divides a
50 MHz root by an integer, so it rounds a request down to 50/n. The rate that
actually ran has to come out of the timing, which is why tools/linktable.py
fits a line through these rows rather than believing the column heading.
"""

import argparse
import os
import sys
import threading
import time

PARAM = "/sys/module/x8h7_drv/parameters"
STATS = "/sys/class/spi_master/spi2/statistics"
PIPE = "/dev/x8h7_ui"

# The byte pipe clamps one write to this, whatever the exchange length
# (X8H7_UI_DATA_MAX in x8h7_ui.c).
# WHAT ONE WRITE MAY CARRY, which stopped being 1024 with driver patch 0016.
#
# This mirrored `X8H7_UI_DATA_MAX` in the byte pipe's driver, where one write
# was one subframe was one exchange - so a long exchange went out carrying
# about 1010 payload bytes and the rest of the wire was padding, and no
# number of concurrent writers changed that.
#
# Patch 0016 splits one write across as many subframes as it needs and sends
# them in a single superframe, so the write may now be as large as the
# exchange. Leaving this at 1024 would have left the sweep measuring the old
# ceiling against the new driver and reporting that nothing had changed -
# which it did, once, before this constant was found.
PIPE_MAX = 65532

# How much a single write may carry at a given exchange length. The driver
# packs a subframe only while
#
#     frame_so_far + 4 + size  <  exchange_bytes - 4 - 4
#
# so a write has to be at most `exchange_bytes - 13` or it is never packed.
#
# THE SECOND FOUR IS THE CHECK WORD, and it was not there until 2026-12-04.
# The check field used to ride outside the transferred length, so the region
# was the transfer less the header alone. It now occupies the last word
# inside the length. A write sized to the old budget overshoots the region by
# three bytes at every length in the ladder, and the coprocessor refuses an
# oversize superframe WHOLE rather than clamping it, so the symptom is a link
# that exchanges its bytes and delivers no payload at all - at every point of
# every sweep.
#
# A WRITE THAT IS TOO LARGE IS DROPPED WITH NO ERROR ANYWHERE THE CALLER CAN
# SEE IT. The pipe's write handler passes the buffer on and returns the count
# it accepted without consulting the result, so the packet is discarded inside
# the driver, the write reports success, and no exchange happens. The first
# run of this script asked for 1024 bytes at a 256-byte exchange and reported
# "no transfers", which is true and says nothing about why.
# The subframe the driver splits a long write into, from X8H7_SUBPKT_MAX in
# its own header, and the four bytes of subframe header each one costs.
SUBPKT_MAX = 1020
SUBHDR = 4
SUPERHDR = 4

# The check word, which sits in the last word of the transfer and is not
# available to the superframe. It mirrors X8H7_CRC_BYTES in the driver's
# header and X8H7_CHECK_BYTES in the coprocessor's, both 4 since 2026-12-04;
# tools/linkpair.py asserts that pair across the two trees.
CHECKWORD = 4


def write_len(size):
    """The largest write the driver will actually pack into ONE exchange.

    A write sized to the exchange does not fit in it. The driver splits one
    write into subframes of at most SUBPKT_MAX and each carries a four-byte
    header, so the payload plus those headers has to fit the superframe's
    payload region. Ask for more and the enqueue refuses partway, sends what
    it has and carries the rest into the NEXT exchange - which measured as
    8107 payload bytes in a 16428-byte exchange, about half of it padding,
    and read as patch 0016 only half working.

    THE TEST IS STRICT, AND IT IS STRICT BECAUSE THE DRIVER'S IS. Corrected
    2026-12-02, and this one character is what kept payload from scaling with
    the exchange length. `x8h7_pkt_enq` accepts a subframe only when

        packed + SUBHDR + size  <  region

    so a packing that comes out EXACTLY equal to the region is refused. This
    function asked for that exact fit, the last subframe of every write was
    turned away, and what had been packed was sent short: at a 4096-byte
    exchange, three subframes of 1020 where the arithmetic said four, so 3060
    payload bytes in a region of 4092 with the rest of the wire padding. The
    shortfall grew with the length, which is why the tables it produced look
    like per-exchange overhead amortizing rather than capacity scaling.

    So this mirrors the driver's bound instead of the geometry. One byte of
    every region therefore goes unused - a property of that strict test, not
    of the wire - and it is left alone here: this file measures the transport
    it is given rather than changing it to suit the measurement.

    Solved by walking down from the budget rather than algebraically: the
    subframe count changes as the payload does, so the closed form has a
    discontinuity at every multiple of SUBPKT_MAX and is easy to get wrong
    by one subframe in the direction that overflows.
    """
    budget = size - SUPERHDR - CHECKWORD
    if budget <= SUBHDR:
        return 1
    p = min(PIPE_MAX, budget)
    while p > 1:
        nsub = (p + SUBPKT_MAX - 1) // SUBPKT_MAX
        if p + nsub * SUBHDR < budget:
            return p
        p -= 1
    return 1

# A point runs for about this long, so a slow clock at the ceiling does not
# take minutes and a fast clock at 256 bytes still gets enough transfers to
# average. The count is derived from a short calibration rather than fixed,
# because one transfer spans four orders of magnitude across this table.
TARGET_SECONDS = 1.5

# CONCURRENT WRITERS DO NOT FILL A LONGER EXCHANGE. MEASURED, AND THE
# ANSWER WAS NO.
#
# The theory was that one writer leaves a long exchange nearly empty because
# a write blocks about 3.95 milliseconds, so several writers would keep the
# driver's queue full and the superframe would carry several subframes.
# Measured at a 12.5 MHz link on 2026-12-01, payload bytes an exchange as
# the COPROCESSOR counts them - which is the receiving end, and the only
# count here worth trusting:
#
#   exchange bytes    1024   4096   16384   65532
#   one writer         987   1006     969     907
#   four writers       989   1016    1007     968
#
# Unchanged. All four threads opened the pipe and wrote - a failure would
# have raised - so the serialization is in the driver, not here: a write is
# enqueued and transferred, so one write is one exchange and writers queue
# behind each other rather than filling one superframe together.
#
# So the default is one, and the option is kept rather than removed because
# the measurement above is the only reason anybody would know not to try it.
#
# AND THE CONCLUSION THIS NOTE DREW FROM IT WAS WRONG. It said that making
# payload scale with the exchange length "needs the DRIVER to accumulate
# queued packets into one superframe before transferring, which is a kernel
# change and not something this script can reach." The kernel change already
# existed - patch 0016 splits ONE write across as many subframes as the
# exchange holds, so a single writer can fill it - and what was still
# capping payload at roughly a thousand bytes was this script asking for one
# byte more than the enqueue would accept, so the last subframe of every
# write was refused and the exchange went out short. See write_len.
#
# The numbers in the table above were taken with that off-by-one in place,
# which is why they sit near 1000 at every length and why four writers
# appeared to help slightly: a second thread's write filled some of the room
# the first one's refusal had left.
WRITERS = 1
MIN_WRITES = 24

# The count is an upper bound and the deadline is what ends a point, so this
# exists to keep the loop finite rather than to size the run. It was 20000,
# which at the fastest clock and the shortest length is worth well under the
# target window - so it would have closed those points early for the same
# reason the calibration did, and silently, since nothing said which of the
# two had ended the run. A row that still manages to end on this cap now
# prints a line saying so.
MAX_WRITES = 400000

# Writes made and not timed before the sampling starts, so the cost of the
# clock change lands in these rather than in a sample.
CAL_DISCARD = 6
# Individually timed writes. An odd count, so the median is a sample rather
# than the mean of two.
CAL_SAMPLES = 9
# How much longer than the median suggests the run is allowed to be. The
# deadline ends the point, so this only has to cover a link that turns out
# faster than its own calibration.
CAL_HEADROOM = 4.0

# Where the clock is left between points and at the end: measured clean over
# 2850 exchanges, so it is the rate at which the host can still command the
# length it needs for the next group.
SAFE_HZ = 25000000

# What THIS run parks at. SAFE_HZ above is the default, chosen at a fast core
# clock; --safe-hz lowers it for a rung whose envelope excludes that rate. Kept
# as a second name because rebinding the constant inside main would need a
# global declaration above its own use as an argument default, which does not
# compile - caught by the compile-before-send check rather than on the board.
PARK_HZ = SAFE_HZ


def read_int(path):
    with open(path) as fh:
        return int(fh.read().strip())


def read_int_opt(path, absent=-1):
    """`read_int`, but a counter the running driver does not publish is -1.

    Used for counters added later than some image this might be run against.
    A row of -1 says the driver predates the counter, which a zero would not:
    zero is a reading and has to stay available to mean one.
    """
    try:
        return read_int(path)
    except (OSError, ValueError):
        return absent


def write_param(name, value):
    with open("%s/%s" % (PARAM, name), "w") as fh:
        fh.write("%d" % value)


# ======================================================================
# ONE READER THREAD FOR THE WHOLE PROCESS, AND NO TIMER ON ITS READS.
# ======================================================================
#
# The byte pipe ignores O_NONBLOCK and has no poll handler, so a read with
# nothing queued blocks until bytes arrive. Each read here used to be bounded
# by a timer signal whose handler raised. If the signal landed after `read`
# had returned bytes but before Python had stored them, the exception unwound
# past the result, and those bytes had already left the driver's queue. The
# same race in tools/board/linkfill_board.py lost exactly one exchange of
# payload in about a fifth of its captures, recorded in docs/MEASURED.md on
# 2026-12-08. Here it would have cut the end off a reply, and the cell would
# have printed n/a.
#
# So a thread blocks in `read` and is never interrupted; every read that
# returns is stored, and the caller waits on a condition with a timeout.
#
# IT IS STARTED ONCE AND NEVER STOPPED, because a blocked read cannot be
# woken, and the driver keeps ONE receive queue for every descriptor. A
# reader left behind by one request would take the next request's reply off
# a second descriptor. One reader for the process, on one descriptor kept
# open, is the only arrangement in which every reply has one place to go.
# The process exits with it still blocked, which is harmless: it is a daemon
# thread holding nothing.


class PipeReader(threading.Thread):
    """Store every read from `fd`, and let a caller wait for a quiet pipe."""

    def __init__(self, fd):
        super().__init__(daemon=True)
        self.fd = fd
        self.cond = threading.Condition()
        self.buf = bytearray()
        self.error = None

    def run(self):
        while True:
            try:
                data = os.read(self.fd, 65536)
            except OSError as exc:
                with self.cond:
                    self.error = exc
                    self.cond.notify_all()
                return
            if not data:
                with self.cond:
                    self.error = EOFError("the pipe returned end of file")
                    self.cond.notify_all()
                return
            with self.cond:
                self.buf += data
                self.cond.notify_all()

    def discard(self):
        """Drop what is buffered: it was sent before the next request."""
        with self.cond:
            self.buf = bytearray()

    def collect(self, seconds, quiet, cap):
        """What arrives within `seconds`, ending once `quiet` passes with
        nothing new after the first bytes, or `cap` bytes are in hand."""
        deadline = time.monotonic() + seconds
        with self.cond:
            while not self.buf and self.error is None:
                left = deadline - time.monotonic()
                if left <= 0.0:
                    break
                self.cond.wait(left)
            last_len = len(self.buf)
            last_t = time.monotonic()
            while self.buf and self.error is None and len(self.buf) < cap:
                now = time.monotonic()
                if now >= deadline or now - last_t >= quiet:
                    break
                self.cond.wait(min(quiet - (now - last_t), deadline - now))
                if len(self.buf) != last_len:
                    last_len = len(self.buf)
                    last_t = time.monotonic()
            out = bytes(self.buf)
            self.buf = bytearray()
        return out


_reader = None


def pipe_reader():
    """The process's one reader, opened on first use. None if the pipe
    cannot be opened."""
    global _reader
    if _reader is None:
        try:
            fd = os.open(PIPE, os.O_RDWR)
        except OSError:
            return None
        _reader = PipeReader(fd)
        _reader.start()
    return _reader


def ask_coprocessor(frame_hex, seconds=3.0, quiet=0.25, cap=65536):
    """Send one prepared frame and return the reply's text, or None.

    THE FRAME IS BUILT BY THE HOST AND PASSED IN AS HEX, the same contract
    x8relay_board.py has, so there is no second implementation of the frame
    format down here to drift from the tested one.

    THE REPLY IS SCANNED AS TEXT RATHER THAN DECODED. The verb answers plain
    key-and-value lines, and this only needs three of them; decoding the
    frame properly would mean carrying the decoder onto the board. The host
    reads the same fields through the real decoder, so a disagreement between
    the two is visible rather than silent.

    THE READ NEEDS A DEADLINE, AND A SIGNAL WAS THE WRONG WAY TO GIVE IT ONE.
    The byte pipe ignores O_NONBLOCK and has no poll handler, so select
    returns at once and the read then blocks forever - the failure that made
    the relay hang. The deadline is now on the wait for `PipeReader`, above,
    and never on the read itself.

    ==================================================================
    THE READ IS A LOOP, AND ONE READ WAS A DEFECT.
    ==================================================================

    This took a single `os.read` and returned whatever had arrived by then.
    The reply is about 880 bytes and the byte pipe hands it over in chunks of
    one exchange's payload - `length - 8`, so 248 bytes at a 256-byte
    exchange, 504 at 512, 1016 at 1024 and above. So at the two shortest
    lengths one read could return the first chunk alone, and the fields the
    caller needs are spread across the whole report: `exchanges` is the first
    line and `isr_us` is the eighteenth of about forty-five. A truncated
    reply loses them, the differencing is skipped, and the cell prints n/a.

    Measured over the 2026-12-04 envelope sweep: every rung lost the two
    coprocessor-sourced columns at 256 and 512 bytes on the 6.25 MHz bus and
    at no other point - identical at a 480 MHz core and a 32 MHz one, so the
    coprocessor's speed was never in it. The slowest bus is simply where
    consecutive chunks arrive too far apart to have coalesced in the pipe
    before the first read is serviced.

    SO IT READS UNTIL THE PIPE GOES QUIET. The first read waits `seconds` for
    the whole round trip - the request still has to be clocked across, served
    and clocked back. Every read after that waits only `quiet`, because a
    reply already arriving continues at one chunk per exchange, which is
    sub-millisecond at every rate this link runs. Silence for `quiet` means
    the reply is complete.

    WHY NOT PARSE THE FRAME HEADER to learn the exact length and stop there.
    It would be exact, and it would put a second implementation of the frame
    layout on the board for the host's tested one to drift from - the thing
    the contract above exists to prevent. A quiet period needs no knowledge
    of the format, and erring long only costs time: a window too short
    truncates the reply and prints n/a, which is the same answer as before
    rather than a wrong number.
    """
    try:
        payload = bytes.fromhex(frame_hex)
    except ValueError:
        return None
    reader = pipe_reader()
    if reader is None:
        return None
    # Bytes already buffered arrived before this request was written, so
    # none of them is its reply. Left in place, an earlier reply's text would
    # come first, and `field` reads the first occurrence of a name.
    reader.discard()
    try:
        os.write(reader.fd, payload)
    except OSError:
        return None
    # The first bytes may take the whole round trip; after them, silence for
    # `quiet` means the reply is complete.
    data = reader.collect(seconds, quiet, cap)
    if not data:
        return None
    return data.decode("utf-8", "replace")


def establish_locally(want_bytes, frame_hex, wire_hex):
    """Move both ends to `want_bytes` and report what each reads back.

    ==================================================================
    WHY THIS HAS TO HAPPEN ON THE BOARD, measured 2026-12-04.
    ==================================================================

    The two ends are moved by two different writes and there is no instant at
    which both are true. The coprocessor is commanded over the byte pipe and
    applies the length one arming later; the controller is moved by writing
    its module parameter. Whichever moves first, the link is mismatched until
    the other follows - and a mismatch does not wait politely:

      - every exchange in the window fails, so each end's own idle run climbs
      - the limit is EIGHT invalid exchanges on both ends
      - a failing link produces exchanges FASTER than a working one, because
        each side re-requests what it did not get

    Eight exchanges at a 12.5 MHz bus is about two milliseconds. The
    controlling computer reaches this board over a network shell, which is
    tens of milliseconds for one command. So driving the two writes from up
    there loses the race by more than an order of magnitude, every time, and
    the symptom is the sentence the sweep used to print for eight of nine
    lengths: "this end reads 256 after being set to 512". Both ends had
    reverted to the fallback, each correctly, each because the other had.

    Here the two writes are consecutive statements in one process, so the
    window is the time it takes to write a sysfs file - microseconds, well
    inside eight exchanges.

    THE REPLY IS WAITED FOR, AND THE FIRST VERSION OF THIS DID NOT WAIT.
    That looked like the tighter window and was the wrong way round. Writing
    to the byte pipe only ENQUEUES the command; the driver clocks it on a
    later exchange, at whatever length is in force then. Moving the
    controller first therefore sent the command itself at the new length to a
    coprocessor still using the old one, so the command was never received at
    all - the coprocessor stayed where it was, the controller sat alone at the
    new length, and it reverted with exactly the same sentence as before.

    The reply is the signal that the command ARRIVED, and the coprocessor
    clocks it at the old length on purpose - one arming of delay - so it is
    receivable. The new length comes into force at the arming after that. So
    the reply landing is the moment the coprocessor moves, and the window to
    close is from there to the parameter write, which is microseconds here.

    Returns nothing; prints one ESTABLISH line that the host parses.
    """
    # THE PARAMETER IS OPENED AND ITS BYTES PREPARED BEFORE THE COMMAND GOES
    # OUT, so that nothing between the reply arriving and the write can be
    # slow. An open, a string format or a first-time page fault inside the
    # window would spend the very microseconds this is protecting.
    param = PARAM + "/exchange_bytes"
    digits = ("%d" % want_bytes).encode("ascii")
    try:
        pfd = os.open(param, os.O_WRONLY)
    except OSError as exc:
        print("ESTABLISH want=%d error=param_open_%s"
              % (want_bytes, exc.errno))
        return

    try:
        # Send the command and wait for its reply, which the coprocessor
        # clocks at the length still in force. The reply arriving is what
        # says the command was received; the new length applies at the next
        # arming, so this is the instant to follow it.
        reply = ask_coprocessor(frame_hex, seconds=3.0)
        if reply is None:
            print("ESTABLISH want=%d error=no_reply_to_command" % want_bytes)
            return
        # THE WORD "refused" ANYWHERE WAS TOO LOOSE. The verb answers
        # "refused <n>" on its first line, but the byte pipe's receive queue
        # can hand back a different reply than the one just asked for - and
        # the `wire` verb's own report contains `sizes_refused`, which made
        # this declare a refusal the coprocessor never made. Checked against
        # 0 refusals in its counters afterwards. Only a line that STARTS with
        # the word counts.
        refused = any(line.strip().startswith("refused")
                      for line in reply.splitlines())
        if refused:
            print("ESTABLISH want=%d error=coprocessor_refused" % want_bytes)
            return
        # ---- the window opens here
        try:
            os.write(pfd, digits)
        except OSError as exc:
            print("ESTABLISH want=%d error=param_write_%s"
                  % (want_bytes, exc.errno))
            return
        # ---- and closes here
    finally:
        os.close(pfd)

    # Let the link run a little at the new length before either end is
    # believed, then read both. A few frames is enough: the apply is one
    # arming and the controller programs its length per transfer.
    time.sleep(0.3)
    reply = ask_coprocessor(wire_hex) if wire_hex else None
    co = field(reply, "exchange_bytes") if reply else None
    host = read_int_opt(param)
    print("ESTABLISH want=%d host=%s co=%s"
          % (want_bytes,
             "none" if host is None else host,
             "none" if co is None else co))


def field(text, name):
    """The integer after `name` in the reply text, or None."""
    if not text:
        return None
    at = text.find(name)
    while at >= 0:
        rest = text[at + len(name):].lstrip()
        digits = ""
        for ch in rest:
            if ch.isdigit():
                digits += ch
            else:
                break
        if digits:
            return int(digits)
        at = text.find(name, at + 1)
    return None


def die_temp_mc():
    """The application processor's die temperature, in millidegrees, or None.

    FROM THE THERMAL FRAMEWORK, which reports millidegrees directly. The zone
    is `cpu-thermal` and its trip points on this image are 95 and 105
    degrees, so a reading near either is throttling territory and the sweep
    says so rather than leaving a slow row unexplained.
    """
    try:
        with open("/sys/class/thermal/thermal_zone0/temp") as fh:
            return int(fh.read().strip())
    except (OSError, ValueError):
        return None


def proc_stat():
    """The aggregate processor line, in clock ticks, plus the core count.

    USER_HZ is 100 here, so this is 10 millisecond resolution - coarse, and
    kept only for the interrupt and whole-chip figures that nothing else
    reports. The per-process figure below has nanosecond resolution and is
    the one the load percentage rests on.
    """
    user = nice = system = idle = iowait = irq = softirq = 0
    cpus = 0
    with open("/proc/stat") as fh:
        for line in fh:
            if line.startswith("cpu "):
                f = [int(x) for x in line.split()[1:9]]
                user, nice, system, idle, iowait, irq, softirq = f[:7]
            elif line.startswith("cpu"):
                cpus += 1
    busy = user + nice + system + irq + softirq
    return {"busy_ticks": busy, "irq_ticks": irq + softirq,
            "idle_ticks": idle + iowait, "cpus": max(1, cpus)}


def snapshot():
    st = proc_stat()
    return {
        "t": time.monotonic(),
        # Nanosecond resolution, and it counts only time this process was
        # actually on a core - the wait while the controller's direct memory
        # access runs is sleep, not work, and must not be counted as load.
        "cpu_ns": time.process_time_ns(),
        "busy_ticks": st["busy_ticks"],
        "irq_ticks": st["irq_ticks"],
        "idle_ticks": st["idle_ticks"],
        "cpus": st["cpus"],
        # Sampled either side of the run, so a rise across one point is
        # visible rather than only the value at the end.
        "lin_temp_mc": die_temp_mc(),
        "bytes": read_int("%s/bytes" % STATS),
        "transfers": read_int("%s/transfers" % STATS),
        "errors": read_int("%s/errors" % STATS),
        "timedout": read_int("%s/timedout" % STATS),
        "crc_checked": read_int("%s/crc_checked" % PARAM),
        "crc_errors": read_int("%s/crc_errors" % PARAM),
        "trx_n": read_int("%s/t_trx_n" % PARAM),
        "trx_sum": read_int("%s/t_trx_sum" % PARAM),
        "reverts": read_int("%s/size_reverts" % PARAM),
        # SENDS THAT FOUND THE COPROCESSOR HOLDING OFF. Measured 2026-12-03
        # at nearly every send under load, so the time a point reports is
        # partly this side waiting rather than the wire or the burst
        # structure. Without it in the window there is no way to tell the
        # three apart afterwards, and the burst figures taken before it was
        # read cannot be separated now.
        "flow_pause": read_int_opt("%s/flow_pause" % PARAM),
    }


def drive(payload, count, writers=1, deadline=None):
    """Write the payload up to `count` times, from `writers` threads at once.

    ONE WRITER CANNOT FILL A LONG EXCHANGE, and the docstring here used to
    say each write was one synchronous exchange - which is what made every
    payload figure in this table a measure of this script rather than of the
    link.

    What is actually true, measured 2026-12-01: a write blocks for a median
    of 3.95 milliseconds whatever the exchange length, so one writer
    produces about 253 writes a second. A superframe holds as many 1020-byte
    subframes as the exchange length allows - sixteen of them at 16384
    bytes - so a single writer leaves a long exchange almost empty, and the
    payload column fell by four every time the length quadrupled. With
    several writers the driver packs them: 6.67 subframes an exchange and
    about 6800 payload bytes at 16384, against 1010 from one writer.

    Threads rather than processes because the write blocks in the kernel,
    which releases the interpreter lock, and because they share the counter
    below. Each gets its OWN descriptor: one descriptor written from several
    threads would interleave at the kernel's discretion, and a subframe is
    one write.

    Returns how many writes actually completed, which is what the payload
    accounting must use - a thread that raises partway must not be counted
    as having written its whole share.

    `deadline` is a `time.monotonic` value past which no further write is
    started, and it is what makes the measured window the length it was asked
    for. Without it the window is however long the calibrated count turns out
    to be worth, and a calibration that overestimated the cost of a write
    closed the 256-byte point after a fifth of the requested time in three
    consecutive runs. With a deadline the count is only an upper bound and
    the clock decides when to stop, so an estimate that is merely in the
    right order still produces a full window.
    """
    if writers <= 1:
        written = 0
        with open(PIPE, "wb", buffering=0) as fh:
            for _ in range(count):
                if deadline is not None and time.monotonic() >= deadline:
                    break
                fh.write(payload)
                written += 1
        return written

    share = [count // writers] * writers
    for i in range(count % writers):
        share[i] += 1
    done = [0] * writers
    failed = [None] * writers

    def run(idx):
        n = 0
        try:
            with open(PIPE, "wb", buffering=0) as fh:
                for _ in range(share[idx]):
                    if deadline is not None and time.monotonic() >= deadline:
                        break
                    fh.write(payload)
                    n += 1
        except OSError as exc:                          # noqa: BLE001
            failed[idx] = exc
        done[idx] = n

    threads = [threading.Thread(target=run, args=(i,))
               for i in range(writers)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    for exc in failed:
        if exc is not None:
            raise exc
    return sum(done)


def calibrate(payload, seconds, writers=1):
    """Time a few writes to choose how many the measured run should do.

    A fixed count cannot serve this table: one exchange is about 50
    microseconds at 256 bytes and 25 MHz, and about 100 milliseconds at the
    ceiling and 5 MHz. A fixed count either finishes before it has averaged
    anything or runs for minutes.

    The target is a parameter rather than a module variable this function
    reassigns. An earlier revision rebound the module constant from `main`
    and declared it global after argparse had already read it as a default,
    which is a compile-time error - and one that `ast.parse` accepts, so it
    reached the board and failed there instead of here.

    What it returns is an upper bound on the count, not the count. The run it
    feeds carries a deadline, so overestimating costs nothing and
    underestimating closes the window early - which is why the headroom below
    is applied in only one direction.

    THE MEAN OF EIGHT WRITES WAS THE DEFECT, and it closed the 256-byte point
    early in three consecutive runs. A write blocks for a millisecond or so,
    while the first one after a clock change carries the cost of the change
    and can block for tens of milliseconds. One such write inside a mean of
    eight moves the estimate by most of its own length: 4.166 MHz calibrated
    at 7.94 milliseconds a write against an actual 1.37, so the run was asked
    for 188 writes where the window wanted about a thousand, and finished in
    0.26 seconds of a requested 1.5.

    Two changes answer that. A discard, so the writes that carry the clock
    change are not timed at all. And the MEDIAN of individually timed writes
    rather than the mean of a block, so one slow write moves the estimate by
    nothing at all rather than by its own length. The samples are taken
    through a single open descriptor, because opening the pipe per sample
    would time the open as well as the write.
    """
    samples = []
    with open(PIPE, "wb", buffering=0) as fh:
        for _ in range(CAL_DISCARD):
            fh.write(payload)
        for _ in range(CAL_SAMPLES):
            t0 = time.monotonic()
            fh.write(payload)
            samples.append(time.monotonic() - t0)

    samples.sort()
    each = samples[len(samples) // 2]
    if each <= 0:
        # THE CAP, NOT THE FLOOR. A write too fast for the clock to resolve
        # means the run needs many of them, and the deadline is what will
        # stop it. Returning the floor here is what the earlier revision did,
        # and it asked for the shortest run possible in the one case that
        # wanted the longest.
        return MAX_WRITES

    # MULTIPLIED BY THE WRITER COUNT, because the calibration above runs one
    # writer and the measured run may not, and each writer only gets its own
    # share of the count.
    n = int(CAL_HEADROOM * seconds / each) * max(1, writers)
    return max(MIN_WRITES, min(MAX_WRITES, n))


def selftest():
    """Check the two behaviors whose absence closed a measured window early.

    No board and no link. `PIPE` is pointed at an ordinary file, which the
    write path accepts unchanged, and `time.monotonic` is replaced only where
    the question is what the arithmetic does with a set of samples rather than
    how long a write really takes.

    Four of the checks below exist to show the deadline still stops a run,
    and one plants the shape of the original defect - a single slow write
    among nine - and fails if the estimate follows the mean.
    """
    global PIPE

    import tempfile

    failures = []
    was_pipe = PIPE
    clock = time.monotonic
    payload = bytes(64)

    def samples_from(spans):
        """The monotonic readings `calibrate` will take for those spans.

        It reads the clock twice per timed write and not at all during the
        discard, so the sequence is two entries a span and nothing else. A
        sequence of any other length means this test and that function have
        drifted apart.
        """
        ticks = []
        t = 0.0
        for s in spans:
            ticks.append(t)
            ticks.append(t + s)
            t += s
        return ticks

    try:
        with tempfile.TemporaryDirectory() as box:
            PIPE = os.path.join(box, "pipe")

            if drive(payload, 100, 1, deadline=clock() - 1.0) != 0:
                failures.append("one writer started a write past the deadline")
            if drive(payload, 7, 1, deadline=clock() + 60.0) != 7:
                failures.append("one writer stopped short of a count a "
                                "distant deadline should not have bounded")
            if drive(payload, 5) != 5:
                failures.append("without a deadline the count was not honored")
            if drive(payload, 200, 4, deadline=clock() - 1.0) != 0:
                failures.append("four writers started a write past the "
                                "deadline")
            if drive(payload, 8, 4, deadline=clock() + 60.0) != 8:
                failures.append("four writers stopped short of a count a "
                                "distant deadline should not have bounded")

            # THE DEFECT, PLANTED. One write of 50 milliseconds among eight of
            # one, which is the first write after a clock change carrying the
            # cost of the change. The mean of that block is 6.4 milliseconds
            # and its median is 1, so an estimate built on the mean asks for
            # about a sixth of the writes the window wants. That is what
            # closed the 256-byte point at 0.26 seconds of a requested 1.5.
            spans = [0.050] + [0.001] * (CAL_SAMPLES - 1)
            ticks = samples_from(spans)
            seq = iter(ticks)
            time.monotonic = lambda: next(seq)
            try:
                got = calibrate(payload, 1.5, 1)
            except StopIteration:
                got = None
                failures.append("calibrate read the clock more than twice "
                                "per timed write, so this test no longer "
                                "describes it")
            finally:
                time.monotonic = clock

            if got is not None:
                by_median = CAL_HEADROOM * 1.5 / 0.001
                by_mean = CAL_HEADROOM * 1.5 / (sum(spans) / len(spans))
                if not 0.9 * by_median <= got <= 1.1 * by_median:
                    failures.append("the estimate was %d, which is not the "
                                    "median's %d" % (got, int(by_median)))
                if got <= 2.0 * by_mean:
                    failures.append("the estimate of %d is close to the "
                                    "mean's %d, so one slow write still "
                                    "moves it" % (got, int(by_mean)))

            # A write too fast for the clock to resolve asks for the cap, so
            # the deadline is what ends the point. The floor here was the
            # earlier behavior and it asked for the shortest run possible.
            seq = iter(samples_from([0.0] * CAL_SAMPLES))
            time.monotonic = lambda: next(seq)
            try:
                got = calibrate(payload, 1.5, 1)
            finally:
                time.monotonic = clock
            if got != MAX_WRITES:
                failures.append("an unresolvable write asked for %d rather "
                                "than the cap of %d" % (got, MAX_WRITES))

            # The writer count multiplies the estimate, because each writer
            # only takes its own share of it.
            seq = iter(samples_from([0.001] * CAL_SAMPLES))
            time.monotonic = lambda: next(seq)
            try:
                one = calibrate(payload, 1.5, 1)
            finally:
                time.monotonic = clock
            seq = iter(samples_from([0.001] * CAL_SAMPLES))
            time.monotonic = lambda: next(seq)
            try:
                four = calibrate(payload, 1.5, 4)
            finally:
                time.monotonic = clock
            if four != min(MAX_WRITES, one * 4):
                failures.append("four writers asked for %d where one asked "
                                "for %d" % (four, one))
    finally:
        PIPE = was_pipe
        time.monotonic = clock

    if failures:
        for f in failures:
            print("selftest FAIL: %s" % f, file=sys.stderr)
        return 1
    print("selftest: ok")
    return 0


def main():
    # CHECKED BEFORE THE PARSER IS BUILT, because `--size` and `--clocks` are
    # required and a selftest has neither to give.
    if "--selftest" in sys.argv[1:]:
        return selftest()

    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--size", type=int, required=True,
                    help="the exchange length already in force on both ends")
    ap.add_argument("--clocks", required=True,
                    help="comma-separated requested link clocks in Hz")
    ap.add_argument("--keep-order", action="store_true",
                    help="drive the clocks in the order given instead of "
                         "sorting them. The host side decides the order and "
                         "prints it; sorting here as well would silently "
                         "undo a deliberate one, and the host cannot tell "
                         "from the rows that it happened")
    ap.add_argument("--seconds", type=float, default=TARGET_SECONDS)
    ap.add_argument("--selftest", action="store_true",
                    help="check the window arithmetic and the deadline with "
                         "no board and no link, and exit")
    ap.add_argument("--writers", type=int, default=WRITERS,
                    help="concurrent writers; 1 reproduces the old "
                         "single-writer behavior, where a long exchange "
                         "goes out nearly empty")
    ap.add_argument("--payload-bytes", type=int,
                    help="cap how much each write carries, independently of "
                         "the exchange length; the exchange still clocks its "
                         "full length, so this separates work proportional "
                         "to the payload from work proportional to the "
                         "exchange")
    ap.add_argument("--payload-hex",
                    help="one well-formed frame, as hex, repeated to fill "
                         "each write; without it the payload is a counting "
                         "pattern, which the far end's framer cannot parse "
                         "and resynchronizes across byte by byte")
    ap.add_argument("--wire-frame",
                    help="a prepared request frame, as hex, that makes the "
                         "coprocessor report its own load counters; sampled "
                         "immediately either side of the timed run")
    ap.add_argument("--establish", type=int, metavar="BYTES",
                    help="move BOTH ends to this length and report what each "
                         "one reads back, then exit without measuring "
                         "anything. Needs --establish-frame. See "
                         "`establish_locally` for why this cannot be done "
                         "from the controlling computer")
    ap.add_argument("--establish-frame",
                    help="the prepared `exch <bytes>` request frame, as hex, "
                         "built by the host like every other frame here")
    ap.add_argument("--safe-hz", type=int, default=SAFE_HZ,
                    help="the rate the link is parked at between groups, "
                         "where a length can still be commanded. THE "
                         "DEFAULT IS ONLY SAFE AT A FAST CORE CLOCK: what "
                         "this end can service depends on the coprocessor's "
                         "core clock, and at 32 MHz a 25 MHz bus does not "
                         "decode at all - so parking there would fail every "
                         "length and produce a table of refusals that reads "
                         "as a measurement")
    args = ap.parse_args()

    # Rebound from the argument so the module-level default stays the value
    # the fast rungs were measured at, rather than being edited per run.
    global PARK_HZ                                        # noqa: PLW0603
    PARK_HZ = args.safe_hz

    if os.geteuid() != 0:
        print("linktable: needs root - the byte pipe is root-only",
              file=sys.stderr)
        return 2
    for path in (PIPE, PARAM, STATS):
        if not os.path.exists(path):
            print("linktable: %s is absent" % path, file=sys.stderr)
            return 2

    # ESTABLISH AND NOTHING ELSE. Done before the length check below, which
    # exists to refuse a MEASUREMENT taken at the wrong length and would
    # refuse this - the one call whose whole job is to change it.
    if args.establish is not None:
        if not args.establish_frame:
            print("linktable: --establish needs --establish-frame",
                  file=sys.stderr)
            return 2
        establish_locally(args.establish, args.establish_frame,
                          args.wire_frame)
        return 0

    seconds = args.seconds

    in_force = read_int("%s/exchange_bytes" % PARAM)
    if in_force != args.size:
        print("linktable: this end is at %d, not the %d it was told to "
              "measure; the host establishes the length and it has moved"
              % (in_force, args.size), file=sys.stderr)
        return 3

    clocks = [int(c) for c in args.clocks.split(",") if c.strip()]
    if not args.keep_order:
        clocks.sort()

    pay_per = write_len(args.size)
    if args.payload_bytes is not None:
        # THE EXCHANGE STILL CLOCKS ITS FULL LENGTH. Only the subframe inside
        # it shrinks, so the wire time and anything proportional to the
        # exchange are unchanged while the parsing is not. That is what makes
        # this a discriminator rather than just a smaller test.
        pay_per = max(1, min(pay_per, args.payload_bytes))
    # The wire carries exactly the exchange length: the check field is the
    # last word inside it as of 2026-12-04, where it used to be two bytes
    # past it and this read `args.size + 2`.
    wire_per = args.size

    # ==================================================================
    # WHAT THE PAYLOAD IS MATTERS, AND THE FIRST VERSION GOT IT WRONG.
    # ==================================================================
    #
    # A counting pattern contains no frame preamble, so the far end's framer
    # finds nothing, shifts one byte and tries again, for every byte of every
    # exchange. Measured 2026-12-01: that put the coprocessor's thread at
    # 13 milliseconds for a 1024-byte exchange, which is 12.7 microseconds a
    # byte, and made it drop most of what arrived. That is a real cost of
    # feeding it noise and it is not the cost of carrying a protocol.
    #
    # With a well-formed frame of a type the far end does not implement, the
    # framer does its ordinary work - find the preamble, read the length,
    # check the field, count the type as unknown, consume it - which is what
    # a load figure should be measuring.
    if args.payload_hex:
        try:
            one = bytes.fromhex(args.payload_hex)
        except ValueError:
            print("linktable: --payload-hex is not hex", file=sys.stderr)
            return 2
        if not one:
            print("linktable: --payload-hex is empty", file=sys.stderr)
            return 2
        reps = max(1, pay_per // len(one))
        payload = one * reps
        pay_per = len(payload)
        shape = "%d copies of a %d-byte frame" % (reps, len(one))
    else:
        payload = bytes((i & 0xFF) for i in range(pay_per))
        shape = "a counting pattern, which the far end cannot parse"

    print("# size %d, wire %d bytes an exchange, one write carries %d: %s"
          % (args.size, wire_per, pay_per, shape))

    for hz in clocks:
        write_param("link_hz", hz)

        # Warm up at the new clock so the first timed write does not carry
        # the first-transfer cost of the change.
        try:
            drive(payload, 8)
        except OSError as exc:
            print("ROW %d %d aborted write_failed %s" % (args.size, hz, exc))
            write_param("link_hz", PARK_HZ)
            break

        # GUARDED LIKE THE OTHER TWO WRITE PATHS, and it was not. The
        # calibration writes to the pipe, so it raises when the length has
        # reverted underneath the point, and an unguarded raise here left the
        # script dead with the clock still at the rate under test. At 1024
        # bytes and 25 MHz on 2026-12-03 that parked nothing, wedged the verb
        # path at a rate this rung cannot carry, and the six longer lengths
        # after it all reported the link dead - six envelope entries that
        # were this traceback rather than the rung.
        try:
            cap = calibrate(payload, seconds, args.writers)
        except OSError as exc:
            print("ROW %d %d aborted write_failed %s" % (args.size, hz, exc))
            write_param("link_hz", PARK_HZ)
            break

        # The coprocessor is asked immediately before and after the timed
        # run, from here rather than from the host, so the window its
        # counters are differenced over is the window the traffic ran in. A
        # read from across the network would put a second of idle link
        # inside the interval and understate its load by that much.
        co0 = ask_coprocessor(args.wire_frame) if args.wire_frame else None

        before = snapshot()
        try:
            n = drive(payload, cap, args.writers,
                      deadline=time.monotonic() + seconds)
        except OSError as exc:
            print("ROW %d %d aborted write_failed %s" % (args.size, hz, exc))
            write_param("link_hz", PARK_HZ)
            break
        after = snapshot()

        # WHICH OF THE TWO ENDED THE POINT, SAID OUT LOUD. The deadline is
        # meant to, and then the window is the one that was asked for. The
        # count ending it means the window was short, which is the condition
        # that made three runs of the 256-byte point weak samples while every
        # row they produced looked like every other row.
        if n >= cap:
            print("# size %d at %d Hz ended on the write cap of %d rather "
                  "than the %.2f second window, so this row averages less "
                  "than it was asked to" % (args.size, hz, cap, seconds))

        co1 = ask_coprocessor(args.wire_frame) if args.wire_frame else None

        still = read_int("%s/exchange_bytes" % PARAM)

        d_t = after["t"] - before["t"]
        d_x = after["transfers"] - before["transfers"]
        d_b = after["bytes"] - before["bytes"]
        d_chk = after["crc_checked"] - before["crc_checked"]
        d_err = after["crc_errors"] - before["crc_errors"]
        d_trxn = after["trx_n"] - before["trx_n"]
        d_trxs = after["trx_sum"] - before["trx_sum"]
        d_rev = after["reverts"] - before["reverts"]
        d_cerr = after["errors"] - before["errors"]
        d_cto = after["timedout"] - before["timedout"]

        # HOW MUCH OF THIS POINT WAS WAITING FOR THE FAR END. Measured
        # 2026-12-03 at nearly every send under load, so the time a point
        # reports is partly this side waiting rather than the wire or the
        # burst structure. Without it differenced over the same window the
        # three cannot be told apart afterwards, which is why the burst
        # figures taken before it was carried cannot be separated now.
        d_pause = -1
        if after["flow_pause"] >= 0 and before["flow_pause"] >= 0:
            d_pause = after["flow_pause"] - before["flow_pause"]

        # WHICH OF THE TWO ENDED THE POINT. The deadline is meant to, and
        # then the window is the length that was asked for. The count ending
        # it means the window was short, which went unnoticed in three runs
        # because every row a short window produced looked like every other
        # row.
        window_end = "cap" if n >= cap else "deadline"

        if d_x <= 0:
            print("ROW %d %d aborted no_transfers" % (args.size, hz))
            write_param("link_hz", PARK_HZ)
            break

        # The coprocessor's own busy time over the same window. Reported as
        # raw deltas, never as a percentage: the reader divides by the window
        # they care about, and a percentage computed here would hide which
        # window it came from.
        # ITS OWN EXCHANGE COUNT IS TAKEN TOO, and it is what makes this
        # usable at long lengths. The window these counters bracket is wider
        # than the timed run by the two verb round trips, and at 65532 bytes
        # one of those costs hundreds of milliseconds - so a percentage over
        # that window is diluted by a varying amount, which is what made the
        # long lengths read 7% to 97% with no physical pattern. Dividing the
        # busy time by the coprocessor's own completed exchanges instead
        # gives a per-exchange cost that the window cannot distort.
        # THE DROP COUNT IS TAKEN TOO, and without it the load figure
        # misleads. `rx_dropped` counts exchanges that completed while the
        # previous completion was still unserviced, so their receive buffer
        # was overwritten. Where that happens the thread runs once per
        # several completions, and busy time divided by completions reads as
        # a fraction of the real per-iteration cost - which is why some cells
        # read almost exactly half.
        co_isr = co_thread = co_ms = co_x = co_drop = co_over = -1
        co_temp = co_temp0 = -100000
        co_cpu = -1
        co_iters = co_consume = co_build = -1
        co_feed = co_verb = -1
        co_fbytes = co_fframes = -1
        co_parse = -1
        if co0 is not None and co1 is not None:
            a_i, a_t = field(co0, "isr_us"), field(co0, "thread_us")
            b_i, b_t = field(co1, "isr_us"), field(co1, "thread_us")
            a_m, b_m = field(co0, "uptime_ms"), field(co1, "uptime_ms")
            a_x, b_x = field(co0, "exchanges"), field(co1, "exchanges")
            a_d, b_d = field(co0, "rx_dropped"), field(co1, "rx_dropped")
            # RENAMED ON THE COPROCESSOR 2026-12-02, and the old name is
            # accepted so a run against an older image still produces a
            # table instead of a column of -1. It counted the previous
            # superframe being clocked AGAIN; it now counts an exchange
            # going out EMPTY, which is what replaced the duplicate. The
            # two are not comparable and the firmware version in the
            # conditions is what tells them apart.
            a_o = field(co0, "tx_empty")
            b_o = field(co1, "tx_empty")
            if a_o is None or b_o is None:
                a_o, b_o = field(co0, "overruns"), field(co1, "overruns")
            if None not in (a_i, a_t, b_i, b_t, a_m, b_m, a_x, b_x,
                            a_d, b_d, a_o, b_o):
                co_isr, co_thread, co_ms = b_i - a_i, b_t - a_t, b_m - a_m
                co_x, co_drop, co_over = b_x - a_x, b_d - a_d, b_o - a_o
            # Its die temperature at the end of the run. Reported as an
            # absolute reading rather than a difference: the point of it is
            # where the part is sitting, and a negative value is the
            # firmware saying it could not read the sensor rather than a
            # cold part.
            t1 = field(co1, "die_temp_mc")
            t0 = field(co0, "die_temp_mc")
            if t1 is not None:
                co_temp = t1
            if t0 is not None:
                co_temp0 = t0

            # THE COPROCESSOR'S CORE CLOCK, carried so the results file can
            # say which one a sweep was taken at. Every microsecond figure
            # that side reports is converted with this rate, and the core
            # clock is a build-time property of the image rather than
            # something settable from here - so two sweeps taken at
            # different core clocks are tables of different experiments, and
            # a reader comparing them has no way to notice without this.
            c = field(co1, "cpu_hz")
            if c is not None:
                co_cpu = c

            # Loop iterations and the two work brackets. The iteration
            # count is what says whether the thread figure is a cost per
            # exchange at all; without it, that figure and the exchange
            # period are the same number for two different reasons.
            a_it, b_it = field(co0, "thread_iters"), field(co1,
                                                           "thread_iters")
            a_cu, b_cu = field(co0, "consume_us"), field(co1, "consume_us")
            a_bu, b_bu = field(co0, "build_us"), field(co1, "build_us")
            a_fu, b_fu = field(co0, "feed_us"), field(co1, "feed_us")
            a_vu, b_vu = field(co0, "verb_us"), field(co1, "verb_us")
            a_pc = field(co0, "frame_parse_calls")
            b_pc = field(co1, "frame_parse_calls")
            if None not in (a_pc, b_pc):
                co_parse = b_pc - a_pc
            a_fb, b_fb = field(co0, "feed_bytes"), field(co1, "feed_bytes")
            a_ff, b_ff = field(co0, "feed_frames"), field(co1,
                                                          "feed_frames")
            if None not in (a_fb, b_fb, a_ff, b_ff):
                co_fbytes = b_fb - a_fb
                co_fframes = b_ff - a_ff
            if None not in (a_it, b_it, a_cu, b_cu, a_bu, b_bu):
                co_iters = b_it - a_it
                co_consume = b_cu - a_cu
                co_build = b_bu - a_bu
            if None not in (a_fu, b_fu, a_vu, b_vu):
                co_feed = b_fu - a_fu
                co_verb = b_vu - a_vu

        # One line per field, so the host side parses rather than guesses and
        # nothing is computed twice.
        print("ROW %d %d writes=%d transfers=%d wall_s=%.6f wire_bytes=%d "
              "payload_bytes=%d trx_n=%d trx_ns=%d crc_checked=%d "
              "crc_errors=%d reverts=%d ctl_errors=%d ctl_timeouts=%d "
              "cpu_ns=%d busy_ticks=%d irq_ticks=%d idle_ticks=%d cpus=%d "
              "co_isr_us=%d co_thread_us=%d co_window_ms=%d "
              "co_exchanges=%d co_dropped=%d co_overruns=%d "
              "lin_temp_mc=%d lin_temp0_mc=%d co_temp_mc=%d "
              "co_temp0_mc=%d co_cpu_hz=%d co_iters=%d co_consume_us=%d "
              "co_build_us=%d co_feed_us=%d co_verb_us=%d "
              "co_feed_bytes=%d co_feed_frames=%d co_parse_calls=%d "
              "flow_pause=%d window_end=%s write_cap=%d "
              "size_after=%d"
              % (args.size, hz, n, d_x, d_t, d_b, n * pay_per, d_trxn,
                 d_trxs, d_chk, d_err, d_rev, d_cerr, d_cto,
                 after["cpu_ns"] - before["cpu_ns"],
                 after["busy_ticks"] - before["busy_ticks"],
                 after["irq_ticks"] - before["irq_ticks"],
                 after["idle_ticks"] - before["idle_ticks"],
                 after["cpus"], co_isr, co_thread, co_ms, co_x,
                 co_drop, co_over,
                 after["lin_temp_mc"] if after["lin_temp_mc"] is not None
                 else -100000,
                 before["lin_temp_mc"] if before["lin_temp_mc"] is not None
                 else -100000,
                 co_temp, co_temp0, co_cpu, co_iters, co_consume,
                 co_build, co_feed, co_verb, co_fbytes, co_fframes,
                 co_parse,
                 d_pause, window_end, cap,
                 still))

        write_param("link_hz", PARK_HZ)

        if still != args.size:
            print("# the length moved to %d under this point, so anything "
                  "measured after it would be at that length instead; "
                  "stopping this group" % still)
            break

    write_param("link_hz", PARK_HZ)
    print("# clock left at %d" % PARK_HZ)
    return 0


if __name__ == "__main__":
    # NO WAY OUT OF THIS SCRIPT MAY LEAVE THE LINK AT A MEASURED RATE.
    #
    # Each abort path parks the clock, and one path did not: an unguarded
    # raise. The clock stayed at the point's rate, and because a rate this
    # rung carries badly also stops the verb path answering, the next thing
    # to touch the link read it as a dead coprocessor. The park is cheap, a
    # single module parameter write, and it is the difference between a
    # failed point and a sweep that cannot continue.
    #
    # The length is deliberately NOT restored here. Both ends have to move
    # together, which needs a verb round trip and belongs to whoever
    # establishes the next length; writing this end alone would turn an
    # agreed pair into a mismatch.
    try:
        _rc = main()
    except BaseException:
        try:
            write_param("link_hz", PARK_HZ)
            print("# clock parked at %d on the way out" % PARK_HZ)
        except Exception:                                   # noqa: BLE001
            pass
        raise
    sys.exit(_rc)
