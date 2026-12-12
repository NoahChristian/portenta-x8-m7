#!/usr/bin/env python3
"""Ask for acquisition blocks continuously for a while. Runs ON the board.

SPDX-License-Identifier: MIT

    python3 adcstream_board.py <request hex> <seconds> <period_s>

Pushed and run by tools/adcstream.py, which decodes what this prints.

WHY ON THE BOARD. The coprocessor keeps one block, the latest, and closes a
new one every 24 ms. A request carried from the host through the one-shot
relay costs a remote process start each time, far longer than a block, so a
host-side loop would see a sample of the stream and could not say how much
it missed. Here the byte pipe stays open and a request leaves every
`period_s`, a fraction of a block, so every block is asked for at least
once and each block's own timestamps show whether any went missing.

DELIBERATELY DUMB, like tools/board/x8relay_board.py: it writes the same
request frame over and over and prints every byte that comes back as hex. The
sequence byte never changes, so the host matches replies by verb and tells
blocks apart by their start time - which is what proves continuity anyway.

OUTPUT
    hex <bytes>          everything received, in order, in 8 KiB lines
    requests <n>         how many requests were written
    bytes <n>            how many bytes came back
    elapsed_s <x>        the measured window
"""

import os
import sys
import threading
import time

DEVICE = "/dev/x8h7_ui"

# ======================================================================
# THE PIPE IS READ BY A THREAD WITH NO TIMER, because a timer can throw
# away a read that already completed.
# ======================================================================
#
# The driver has no poll handler and ignores O_NONBLOCK, so the only way to
# bound a read on one thread is a timer signal whose handler raises. This
# script used to end a read that way after every request, about 125 times a
# second at the default period. If the signal lands after `read` has
# returned bytes but before Python has stored them, the exception unwinds
# past the result, and those bytes have already left the driver's queue.
# The same race in tools/board/linkfill_board.py lost exactly one exchange of
# payload in about a fifth of its captures, recorded in docs/MEASURED.md on
# 2026-12-08, with no check error anywhere to show it.
#
# Here the reader blocks in `read` and is never interrupted, so every read
# that returns is stored. The main thread writes requests on the clock.
# Neither holds anything the other waits for: the driver's read sleeps
# before it takes its queue lock, and writes do not touch that lock.
#
# THE WINDOW'S END IS A SNAPSHOT, NOT A STOP. The reader is still blocked in
# `read` when the window closes and cannot be woken, so the bytes are taken
# at that instant and the process exits with the thread still waiting. Each
# read is appended whole under the lock, so the snapshot holds whole reads
# only. Bytes that arrive after it belong to no request this window counts.


class Reader(threading.Thread):
    """Append every read from `fd` to `got`, until the process exits."""

    def __init__(self, fd):
        super().__init__(daemon=True)
        self.fd = fd
        self.lock = threading.Lock()
        self.got = bytearray()
        self.error = None

    def run(self):
        while True:
            try:
                chunk = os.read(self.fd, 65536)
            except OSError as exc:
                self.error = exc
                return
            if not chunk:
                return
            with self.lock:
                self.got += chunk

    def take(self):
        """Everything read so far, removed from the buffer."""
        with self.lock:
            out = bytes(self.got)
            self.got = bytearray()
        return out


def main(argv):
    if len(argv) != 4:
        print("usage: adcstream_board.py <request hex> <seconds> <period_s>",
              file=sys.stderr)
        return 2
    request = bytes.fromhex(argv[1])
    seconds = float(argv[2])
    period = float(argv[3])

    fd = os.open(DEVICE, os.O_RDWR)
    reader = Reader(fd)
    reader.start()

    # Whatever an earlier user left queued is not this window's data.
    time.sleep(0.2)
    reader.take()

    requests = 0
    t0 = time.monotonic()
    while True:
        now = time.monotonic()
        if now - t0 >= seconds:
            break
        os.write(fd, request)
        requests += 1
        # Requests leave on a fixed schedule from t0, so a slow write does
        # not stretch every later period.
        nxt = t0 + requests * period
        wait = nxt - time.monotonic()
        if wait > 0:
            time.sleep(wait)
    # The last request's answer.
    time.sleep(0.3)
    out = reader.take()
    elapsed = time.monotonic() - t0

    if reader.error is not None:
        print("adcstream_board: the read failed: %s" % reader.error,
              file=sys.stderr)
        sys.stdout.flush()
        os._exit(1)

    hexed = out.hex()
    for i in range(0, len(hexed), 16384):
        print("hex " + hexed[i:i + 16384])
    print("requests %d" % requests)
    print("bytes %d" % len(out))
    print("elapsed_s %.3f" % elapsed)
    sys.stdout.flush()
    # The reader is still blocked in `read` and nothing can wake it, so the
    # process leaves without waiting for it or closing the descriptor under
    # it.
    os._exit(0)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
