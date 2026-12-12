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
beside V_TXFILL in m7/src/verbs.c, which explains that restarting it would look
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

The same contract tools/board/x8relay_board.py and
tools/board/linktable_board.py have:
there is no second implementation of the frame format down here to drift from
the tested one in tools/linkframe.py. This script does not know what a frame
is - it writes the bytes it was handed and prints the bytes it read.

==========================================================================
THE READ NEEDS A DEADLINE, AND IT IS NEVER PUT ON THE READ ITSELF.
==========================================================================

The byte pipe ignores O_NONBLOCK and has no poll handler, so select returns at
once and the read then blocks forever. An earlier relay hung on exactly this,
producing no output and no error until it was killed by hand - recorded in
tools/board/linktable_board.py. A thread does the blocking reads here, and the
deadlines are on waiting for it; see the note above `Reader`.

THE STANDARD LIBRARY HERE IS TRIMMED. The board's Python does not ship
`statistics`, measured by another tool in this directory failing on it, so
this one imports nothing beyond `os`, `sys`, `threading` and `time`, each of
which the board was seen to have. The output is hexadecimal from
`bytes.hex()` rather than base64 for the same reason: it costs twice the
bytes over the wire and needs no import at all.
"""
import os
import sys
import threading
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


# ======================================================================
# THE HOST QUEUE'S DROPS, BRACKETING THE WHOLE CAPTURE.
# ======================================================================
#
# A subframe that arrives while the byte pipe's queue is full is dropped
# whole by the driver and counted there, never on the wire. The far end
# counted it as delivered, so a capture that ignored this count would match
# produced against delivered plus dropped plus left only by luck. Read after
# the drain and after the tail, so every byte this capture keeps falls
# between the two readings. Printed only when read; a reader treats a
# missing count as a failure, not as zero.
UI = "/sys/module/x8h7_ui/parameters/"
UI_WANT = ("ui_rx_dropped", "ui_rx_dropped_subframes")


def ui_snapshot():
    """The byte pipe's drop counters now, as far as they can be read."""
    got = {}
    for name in UI_WANT:
        try:
            fh = open(UI + name, "r")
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


# ======================================================================
# THE PIPE IS READ BY A THREAD THAT NOTHING INTERRUPTS.
# ======================================================================
#
# Every read here used to be bounded by a timer signal whose handler raised.
# If the signal landed after `read` had returned bytes but before Python had
# stored them, the exception unwound past the result, and those bytes were
# already out of the driver's queue. While the window ended on that timer,
# at a 256-byte exchange, where the reader is woken about 3600 times a
# second and each read returns one exchange's subframe, it lost exactly one
# exchange of payload in about a fifth of captures at 256 and 512 bytes,
# with no check error anywhere. That was recorded for days as a defect of
# the return path. docs/MEASURED.md has the evidence, 2026-12-08.
#
# The first repair ended the window on the clock and kept the timer as a
# watchdog on a read blocked through a silence, with a sentinel-filled
# buffer to detect the race it left. This removes the timer instead: a
# thread blocks in `read` and is never interrupted, every read that returns
# is stored, and each deadline below is on waiting for that thread. No read
# can be thrown away, so there is nothing left to detect.
#
# THE PROCESS LEAVES WITH THE THREAD STILL BLOCKED, because a blocked read
# cannot be woken. `main` exits through `os._exit` for that reason, without
# closing the descriptor under it.


class Reader(threading.Thread):
    """Store every read from `fd`; let the caller take what has arrived."""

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

    def until_quiet(self, seconds, quiet):
        """Take what arrives until the pipe has been silent for `quiet`, or
        `seconds` pass. The silence is timed from the call and from each new
        arrival, so an empty pipe ends this after `quiet`. A quiet period is
        how the end of a reply is recognized without this script knowing the
        frame format."""
        now = time.monotonic()
        deadline = now + seconds
        with self.cond:
            last_len = len(self.buf)
            last_t = now
            while self.error is None:
                now = time.monotonic()
                if now >= deadline or now - last_t >= quiet:
                    break
                self.cond.wait(min(quiet - (now - last_t), deadline - now))
                if len(self.buf) != last_len:
                    last_len = len(self.buf)
                    last_t = time.monotonic()
            return self._take()

    def for_window(self, seconds, cap):
        """Take what arrives in `seconds`, or as soon as `cap` bytes are in
        hand when `cap` is nonzero. Silence does not end this: a window with
        no traffic is a result, not a finished reply."""
        deadline = time.monotonic() + seconds
        with self.cond:
            while self.error is None and not (cap and len(self.buf) >= cap):
                left = deadline - time.monotonic()
                if left <= 0.0:
                    break
                self.cond.wait(left)
            return self._take()

    def _take(self):
        out = bytes(self.buf)
        self.buf = bytearray()
        return out


def leave(code):
    """Exit without waiting for the reader, which is blocked in `read`."""
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(code)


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

    reader = Reader(fd)
    reader.start()

    # ==================================================================
    # DRAIN FIRST, AND DISCARD WHAT COMES OUT.
    # ==================================================================
    #
    # Anything already queued was produced before this capture and belongs
    # to no known point in the counter. Counting it would put an arbitrary
    # byte at the head of the stream, and the scanner synchronizes on the
    # first byte it sees - so a stale byte there would make the first real
    # byte look like a discontinuity. Reported so a large number is visible
    # rather than silently absorbed.
    drained = len(reader.until_quiet(settle, 0.2))
    ui_before = ui_snapshot()

    try:
        os.write(fd, arm)
        # The arming reply and every pattern byte after it are the body.
        drv_before = drv_snapshot()
        body_bytes = reader.for_window(seconds, cap)
        drv_after = drv_snapshot()

        os.write(fd, disarm)
    except OSError as exc:
        sys.stderr.write("linkfill_board: write failed: %s\n" % exc)
        leave(1)
    # Now a quiet period is the right end: the generator has been told to
    # stop, so silence means the reply has arrived and nothing follows.
    tail_bytes = reader.until_quiet(5.0, 0.3)
    ui_after = ui_snapshot()

    if reader.error is not None:
        sys.stderr.write("linkfill_board: read failed: %s\n" % reader.error)
        leave(1)

    blob = body_bytes + tail_bytes
    print("drained %d" % drained)
    print("body %d" % len(body_bytes))
    print("tail %d" % len(tail_bytes))
    print("bytes %d" % len(blob))
    for name in DRV_WANT:
        if name in drv_before:
            print("drv_before %s %d" % (name, drv_before[name]))
        if name in drv_after:
            print("drv_after %s %d" % (name, drv_after[name]))
    for name in UI_WANT:
        if name in ui_before:
            print("ui_before %s %d" % (name, ui_before[name]))
        if name in ui_after:
            print("ui_after %s %d" % (name, ui_after[name]))
    text = blob.hex()
    for i in range(0, len(text), LINE_HEX):
        print("hex %s" % text[i:i + LINE_HEX])
    print("end")
    leave(0)


if __name__ == "__main__":
    sys.exit(main())
