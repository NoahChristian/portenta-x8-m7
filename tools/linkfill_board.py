#!/usr/bin/env python3
"""Capture the return-path counting pattern off the byte pipe. RUNS ON THE
BOARD.

SPDX-License-Identifier: MIT

Pushed and run by tools/linkfill.py. Not meant to be invoked by hand, though
it does no harm if it is: it reads the pipe and writes two prepared frames to
it, and the second of those turns the generator off.

==========================================================================
WHY THE ARMING FRAME IS SENT FROM INSIDE THE CAPTURE.
==========================================================================

The generator's counter runs from boot and is never restarted - see the note
beside V_TXFILL in m7/src/main.c, which explains that restarting it would look
exactly like the duplicated exchange the pattern exists to detect. So the only
way to know how many bytes it produced during a window is to read `fill_total`
at both ends of that window.

Doing that as three separate round trips would leave two intervals in which
the generator is running and nothing is reading, and every byte produced in
those intervals is lost for want of a reader rather than for any defect. The
loss this tool measures would then be dominated by the tool.

So one descriptor is opened ONCE and never closed until the end: the arming
frame goes out on it, the stream is read on it, and the disarming frame goes
out on it. Both verb replies are therefore inside the captured stream, which
is where tools/linkfill.py reads the two totals from. Nothing happens to the
pipe between the two readings that this capture did not see.

==========================================================================
THE FRAMES ARE BUILT BY THE HOST AND PASSED AS HEX.
==========================================================================

The same contract tools/x8relay_board.py and tools/linktable_board.py have:
there is no second implementation of the frame format down here to drift from
the tested one in tools/linkframe.py. This script does not know what a frame
is - it writes the bytes it was handed and prints the bytes it read.

==========================================================================
THE READ NEEDS A DEADLINE DELIVERED BY A SIGNAL.
==========================================================================

The byte pipe ignores O_NONBLOCK and has no poll handler, so select returns at
once and the read then blocks forever. An earlier relay hung on exactly this,
producing no output and no error until it was killed by hand - recorded in
tools/linktable_board.py. Every read here is bounded by setitimer.

THE STANDARD LIBRARY HERE IS TRIMMED. The board's Python does not ship
`statistics`, measured by another tool in this directory failing on it, so
this one imports nothing beyond `os`, `signal`, `sys` and `time`. The output
is hexadecimal from `bytes.hex()` rather than base64 for the same reason: it
costs twice the bytes over the wire and needs no import at all.
"""
import os
import signal
import sys
import time

PIPE = "/dev/x8h7_ui"

# ======================================================================
# THE DRIVER'S OWN COUNTERS, READ FROM IN HERE RATHER THAN BY THE HOST.
# ======================================================================
#
# The host brackets its counter reads around this whole script: the drain,
# then the window, then a tail read of up to five seconds. At a two-second
# window that rounds away. At a tenth of a second the call is mostly drain
# and tail, and a delta taken across it describes none of the three - which
# made one window sweep report 26231 driver exchanges in what was nominally
# half a second, a figure the link cannot carry at any length.
#
# These two are read either side of the body read alone, so they bracket the
# WINDOW exactly. Reading sysfs costs no link traffic, so taking them here
# changes nothing about what is being measured.
#
# THE COPROCESSOR'S OWN EXCHANGE COUNT CANNOT JOIN THEM, because it is
# published by a verb and a verb is link traffic inside the window it would
# be measuring. So the host keeps its call-spanning pair for the comparison
# against that count, and reports these separately rather than mixing two
# intervals in one subtraction.
DRV = "/sys/module/x8h7_drv/parameters/"
DRV_WANT = ("crc_errors", "crc_checked")


def drv_snapshot():
    """The driver's exchange counters now, as far as they can be read."""
    got = {}
    for name in DRV_WANT:
        try:
            fh = open(DRV + name, "r")
        except OSError:
            continue
        try:
            got[name] = int(fh.read().strip())
        except ValueError:
            pass
        finally:
            fh.close()
    return got

# Hexadecimal characters per printed line. A single line of several megabytes
# is awkward to move and awkward to read in a transcript; the host joins these
# back together in order, so the split carries no meaning.
LINE_HEX = 4096


class ReadTimeout(Exception):
    pass


def _alarm(signum, frame):
    del signum, frame
    raise ReadTimeout()


# ======================================================================
# THE TIMER MUST NOT END A WINDOW WHILE BYTES ARE ARRIVING, because the
# exception it raises can throw away a read that already completed.
# ======================================================================
#
# If SIGALRM lands after `read` has returned bytes but before Python has
# stored them, the exception unwinds past the result, and those bytes are
# already out of the driver's queue. This window used to end on a timer set
# to the time left, so at a 256-byte exchange, where the reader is woken
# about 3600 times a second and each read returns one exchange's subframe,
# the timer nearly always fired into a read returning data. It lost exactly
# one exchange of payload in about a fifth of captures at 256 and 512 bytes,
# with no check error anywhere, and that was recorded for days as a defect
# of the return path. Shown 2026-12-08 by reading into a sentinel-filled
# buffer: each of the 4 losses in 25 timer-ended captures held a discarded
# read of exactly that exchange's payload, 244 or 500 bytes, and no capture
# without a loss held one. Ended by the clock instead, 40 captures at the
# two lengths lost nothing.
#
# So the window ends by checking the clock after each read, and the timer is
# only a watchdog on a read that is blocked: `quiet` where one is asked for,
# WATCHDOG_S otherwise. A watchdog can still fire just as a record arrives
# after a silence. That case is detected rather than ruled out: every read
# goes into a buffer of SENTINEL bytes restored after each read, so a read
# the exception discarded leaves bytes in it, and they are counted and
# reported for the host to refuse the capture on.
WATCHDOG_S = 1.0
READ_BYTES = 65536
SENTINEL = 0xEE
_SENTINEL_BLOCK = bytes([SENTINEL]) * READ_BYTES


def read_until_quiet(fd, seconds, quiet, cap, chunks, discarded):
    """Read into `chunks` until `seconds` elapse, `cap` bytes arrive, or the
    pipe stays silent for `quiet`.

    Returns the number of bytes added. A quiet period is how the end of a
    reply is recognized without this script knowing the frame format. Each
    read the watchdog's exception discarded is appended to `discarded` as
    the number of bytes it left in the buffer, which can read one short when
    its last byte happens to equal the sentinel.
    """
    got = 0
    deadline = time.monotonic() + seconds
    buf = bytearray(_SENTINEL_BLOCK)
    while True:
        left = deadline - time.monotonic()
        if left <= 0.0:
            break
        budget = quiet if quiet > 0.0 else WATCHDOG_S
        signal.setitimer(signal.ITIMER_REAL, budget)
        try:
            n = os.readv(fd, [buf])
        except ReadTimeout:
            signal.setitimer(signal.ITIMER_REAL, 0)
            if buf.count(SENTINEL) != READ_BYTES:
                last = READ_BYTES
                while last > 0 and buf[last - 1] == SENTINEL:
                    last -= 1
                discarded.append(last)
                buf[:last] = _SENTINEL_BLOCK[:last]
            if quiet > 0.0:
                break
            continue
        except OSError:
            break
        finally:
            signal.setitimer(signal.ITIMER_REAL, 0)
        if n <= 0:
            break
        chunks.append(bytes(buf[:n]))
        buf[:n] = _SENTINEL_BLOCK[:n]
        got += n
        if cap and got >= cap:
            break
    return got


def main():
    if len(sys.argv) != 6:
        sys.stderr.write("usage: linkfill_board.py <arm_hex> <disarm_hex> "
                         "<seconds> <cap_bytes> <settle_seconds>\n")
        return 2
    try:
        arm = bytes.fromhex(sys.argv[1])
        disarm = bytes.fromhex(sys.argv[2])
        seconds = float(sys.argv[3])
        cap = int(sys.argv[4])
        settle = float(sys.argv[5])
    except ValueError as exc:
        sys.stderr.write("linkfill_board: bad argument: %s\n" % exc)
        return 2

    try:
        fd = os.open(PIPE, os.O_RDWR)
    except OSError as exc:
        sys.stderr.write("linkfill_board: cannot open %s: %s\n" % (PIPE, exc))
        return 1

    old = signal.signal(signal.SIGALRM, _alarm)
    try:
        # ==============================================================
        # DRAIN FIRST, AND DISCARD WHAT COMES OUT.
        # ==============================================================
        #
        # Anything already queued was produced before this capture and
        # belongs to no known point in the counter. Counting it would put an
        # arbitrary byte at the head of the stream, and the scanner
        # synchronizes on the first byte it sees - so a stale byte there
        # would make the first real byte look like a discontinuity. Reported
        # so a large number is visible rather than silently absorbed.
        stale = []
        drained = read_until_quiet(fd, settle, 0.2, 0, stale, [])

        chunks = []
        discarded = []
        os.write(fd, arm)
        # The arming reply and every pattern byte after it land in `chunks`.
        # QUIET IS NOT A STOP CONDITION HERE: a window with no traffic is a
        # result, not a finished reply, so the quiet budget is the whole
        # remaining window and only the deadline or the cap ends it.
        drv_before = drv_snapshot()
        body = read_until_quiet(fd, seconds, 0.0, cap, chunks, discarded)
        drv_after = drv_snapshot()

        os.write(fd, disarm)
        # Now a quiet period is the right end: the generator has been told to
        # stop, so silence means the reply has arrived and nothing follows.
        tail = read_until_quiet(fd, 5.0, 0.3, 0, chunks, discarded)

        blob = b"".join(chunks)
        print("discarded %d" % len(discarded))
        for n in discarded:
            print("discarded_bytes %d" % n)
        print("drained %d" % drained)
        print("body %d" % body)
        print("tail %d" % tail)
        print("bytes %d" % len(blob))
        for name in DRV_WANT:
            if name in drv_before:
                print("drv_before %s %d" % (name, drv_before[name]))
            if name in drv_after:
                print("drv_after %s %d" % (name, drv_after[name]))
        text = blob.hex()
        for i in range(0, len(text), LINE_HEX):
            print("hex %s" % text[i:i + LINE_HEX])
        print("end")
        return 0
    finally:
        signal.signal(signal.SIGALRM, old)
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
