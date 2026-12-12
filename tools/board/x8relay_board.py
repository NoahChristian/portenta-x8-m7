#!/usr/bin/env python3
"""One request/response cycle against the byte pipe. Runs ON the board.

SPDX-License-Identifier: MIT

WHY THIS EXISTS. `/dev/x8h7_ui` is root-owned and a read of it blocks until
bytes arrive, while the debug bridge gives no persistent session - so a host
cannot hold the device open across a write and a read. `tools/x8link.py` says
as much where its bridge transport refuses to read, and names a board-side
relay as the right shape. This is that relay.

DELIBERATELY DUMB. It takes a frame as hex, writes it, waits for bytes, and
prints what came back as hex. It knows nothing about frames, verbs or
checksums: all of that stays in the host tools, where it is already tested.
A relay that understood the protocol would be a second implementation of it,
and the two would drift.

EXIT CODES
    0   bytes came back, printed as hex on stdout
    3   nothing came back before the timeout - said plainly, because a silent
        empty result would read as a successful exchange of nothing
    2   the device could not be opened or written
"""

import os
import sys
import threading
import time


DEVICE = "/dev/x8h7_ui"

# Silence after the first bytes that ends a reply. An answer longer than one
# exchange arrives in pieces, one exchange's payload at a time, and those
# follow each other in well under a millisecond at every rate this link runs.
QUIET_S = 0.25


# ======================================================================
# THE PIPE IS READ BY A THREAD WITH NO TIMER ON ITS READS.
# ======================================================================
#
# THE DRIVER IGNORES O_NONBLOCK AND HAS NO POLL HANDLER, and both halves of
# that matter:
#
#   * `x8h7_ui_read` calls `wait_event_interruptible` unconditionally, so a
#     read with nothing queued does not return however the file was opened.
#   * With no `.poll`, the kernel reports the file permanently ready, so
#     `select` returns at once and says nothing about whether bytes exist.
#
# So the obvious shape - select, then read - returns immediately from the
# select and then blocks forever in the read, and the caller's own timeout
# never runs. That is what made this relay hang: the channel carrying it
# expired first, which reads as a network fault.
#
# The read used to be bounded by a timer signal whose handler raised. If the
# signal landed after `read` had returned bytes but before Python had stored
# them, the exception unwound past the result, and those bytes had already
# left the driver's queue. The same race in tools/board/linkfill_board.py lost
# exactly one exchange of payload in about a fifth of its captures, recorded
# in docs/MEASURED.md on 2026-12-08. Here it would cut a reply short, and the
# host would see a frame that does not decode.
#
# So a thread blocks in `read` and is never interrupted, every read that
# returns is stored, and the deadline is on the wait for it. The process
# leaves with the thread still blocked, which nothing can wake.


class Reader(threading.Thread):
    """Store every read from `fd`, and let the caller wait for a quiet pipe."""

    def __init__(self, fd):
        super().__init__(daemon=True)
        self.fd = fd
        self.cond = threading.Condition()
        self.buf = bytearray()
        self.error = None

    def run(self):
        while True:
            try:
                data = os.read(self.fd, 4096)
            except OSError as exc:
                with self.cond:
                    self.error = exc
                    self.cond.notify_all()
                return
            if not data:
                return
            with self.cond:
                self.buf += data
                self.cond.notify_all()

    def collect(self, seconds, quiet):
        """What arrives within `seconds`, ending once `quiet` passes with
        nothing new after the first bytes."""
        deadline = time.monotonic() + seconds
        with self.cond:
            while not self.buf and self.error is None:
                left = deadline - time.monotonic()
                if left <= 0.0:
                    break
                self.cond.wait(left)
            last_len = len(self.buf)
            last_t = time.monotonic()
            while self.buf and self.error is None:
                now = time.monotonic()
                if now >= deadline or now - last_t >= quiet:
                    break
                self.cond.wait(min(quiet - (now - last_t), deadline - now))
                if len(self.buf) != last_len:
                    last_len = len(self.buf)
                    last_t = time.monotonic()
            return bytes(self.buf), self.error


def leave(code):
    """Exit without waiting for the reader or closing the descriptor under
    it: it is blocked in `read`, and nothing can wake it."""
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(code)


def main(argv):
    if len(argv) < 2:
        print(f"usage: {os.path.basename(argv[0])} <hex frame> [timeout_s]",
              file=sys.stderr)
        return 2

    try:
        payload = bytes.fromhex(argv[1])
    except ValueError as exc:
        print(f"relay: not hex: {exc}", file=sys.stderr)
        return 2
    timeout = float(argv[2]) if len(argv) > 2 else 3.0

    # Opened blocking, because O_NONBLOCK buys nothing here - see the note
    # above Reader - and asking for it would suggest the reads are
    # non-blocking when they are not.
    try:
        fd = os.open(DEVICE, os.O_RDWR)
    except OSError as exc:
        print(f"relay: cannot open {DEVICE}: {exc}", file=sys.stderr)
        return 2

    # Started before the write, so the reply has a reader the moment it
    # arrives. Whatever an earlier user left queued is read too, as it was
    # when this relay read the pipe itself; the host matches replies by
    # sequence number.
    reader = Reader(fd)
    reader.start()

    try:
        os.write(fd, payload)
    except OSError as exc:
        print(f"relay: write failed: {exc}", file=sys.stderr)
        leave(2)

    # COLLECT UNTIL THE PIPE GOES QUIET rather than stopping at the first
    # chunk, because an answer longer than one exchange arrives in pieces:
    # the superframe payload declares at most 248 bytes and a subframe of it
    # carries 244, while a whoami answer is 258 framed. Returning the first
    # piece would look like a corrupt frame rather than an incomplete one.
    got, error = reader.collect(timeout, QUIET_S)
    if error is not None:
        print(f"relay: read failed: {error}", file=sys.stderr)

    if not got:
        print(f"relay: nothing within {timeout}s", file=sys.stderr)
        leave(3)

    print(got.hex())
    leave(0)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
