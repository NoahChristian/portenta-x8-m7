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
import signal
import sys
import time


DEVICE = "/dev/x8h7_ui"


class ReadTimeout(Exception):
    pass


def _alarm(signum, frame):
    del signum, frame
    raise ReadTimeout()


def bounded_read(fd, size, seconds):
    """Read with a deadline, by interrupting the kernel rather than polling.

    THE DRIVER IGNORES O_NONBLOCK AND HAS NO POLL HANDLER, and both halves of
    that matter:

      * `x8h7_ui_read` calls `wait_event_interruptible` unconditionally, so a
        read with nothing queued does not return however the file was opened.
      * With no `.poll`, the kernel reports the file permanently ready, so
        `select` returns at once and says nothing about whether bytes exist.

    So the obvious shape - select, then read - returns immediately from the
    select and then blocks forever in the read, and the caller's own timeout
    never runs. That is what made this relay hang: the channel carrying it
    expired first, which reads as a network fault.

    The wait IS interruptible, so a signal breaks it and the read returns.
    A handler that raises is what turns that into a timeout here, because
    Python otherwise retries a read interrupted by a signal.
    """
    old = signal.signal(signal.SIGALRM, _alarm)
    signal.setitimer(signal.ITIMER_REAL, seconds)
    try:
        return os.read(fd, size)
    except ReadTimeout:
        return b""
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
        signal.signal(signal.SIGALRM, old)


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

    # Opened blocking, because O_NONBLOCK buys nothing here - see
    # bounded_read - and asking for it would suggest the reads below are
    # non-blocking when they are not.
    try:
        fd = os.open(DEVICE, os.O_RDWR)
    except OSError as exc:
        print(f"relay: cannot open {DEVICE}: {exc}", file=sys.stderr)
        return 2

    try:
        try:
            os.write(fd, payload)
        except OSError as exc:
            print(f"relay: write failed: {exc}", file=sys.stderr)
            return 2

        # COLLECT FOR THE WHOLE WINDOW rather than stopping at the first
        # chunk, because an answer longer than one exchange arrives in
        # pieces: the superframe payload declares at most 248 bytes and a
        # subframe of it carries 244, while a whoami answer is 258 framed.
        # Returning the first piece would look like a corrupt frame rather
        # than an incomplete one.
        got = bytearray()
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            step = 0.25 if remaining > 0.25 else remaining
            try:
                chunk = bounded_read(fd, 4096, step)
            except OSError as exc:
                print(f"relay: read failed: {exc}", file=sys.stderr)
                break
            if chunk:
                got += chunk
            elif got:
                break   # it went quiet after sending something

        if not got:
            print(f"relay: nothing within {timeout}s", file=sys.stderr)
            return 3

        print(got.hex())
        return 0
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
