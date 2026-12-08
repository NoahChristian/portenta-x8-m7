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

DELIBERATELY DUMB, like tools/x8relay_board.py: it writes the same request
frame over and over and prints every byte that comes back as hex. The
sequence byte never changes, so the host matches replies by verb and tells
blocks apart by their start time - which is what proves continuity anyway.

OUTPUT
    hex <bytes>          everything received, in order, in 8 KiB lines
    requests <n>         how many requests were written
    bytes <n>            how many bytes came back
    elapsed_s <x>        the measured window
"""

import os
import signal
import sys
import time

DEVICE = "/dev/x8h7_ui"


class _Tick(Exception):
    pass


def _alarm(signum, frame):
    del signum, frame
    raise _Tick()


def read_for(fd, seconds):
    """Read until `seconds` pass. The driver has no poll and ignores
    O_NONBLOCK, so a timer signal is the only way to bound a read - see
    tools/x8relay_board.py for the measurement behind that."""
    got = bytearray()
    deadline = time.monotonic() + seconds
    old = signal.signal(signal.SIGALRM, _alarm)
    try:
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                break
            signal.setitimer(signal.ITIMER_REAL, left)
            try:
                chunk = os.read(fd, 65536)
            except _Tick:
                break
            finally:
                signal.setitimer(signal.ITIMER_REAL, 0)
            if chunk:
                got += chunk
    finally:
        signal.signal(signal.SIGALRM, old)
    return bytes(got)


def main(argv):
    if len(argv) != 4:
        print("usage: adcstream_board.py <request hex> <seconds> <period_s>",
              file=sys.stderr)
        return 2
    request = bytes.fromhex(argv[1])
    seconds = float(argv[2])
    period = float(argv[3])

    fd = os.open(DEVICE, os.O_RDWR)
    out = bytearray()
    requests = 0
    t0 = time.monotonic()
    try:
        # Whatever an earlier user left queued is not this window's data.
        read_for(fd, 0.2)
        t0 = time.monotonic()
        while time.monotonic() - t0 < seconds:
            os.write(fd, request)
            requests += 1
            out += read_for(fd, period)
        # The last request's answer.
        out += read_for(fd, 0.3)
    finally:
        os.close(fd)
    elapsed = time.monotonic() - t0

    hexed = out.hex()
    for i in range(0, len(hexed), 16384):
        print("hex " + hexed[i:i + 16384])
    print("requests %d" % requests)
    print("bytes %d" % len(out))
    print("elapsed_s %.3f" % elapsed)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
