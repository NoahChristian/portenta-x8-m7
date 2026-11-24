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
import select
import sys


DEVICE = "/dev/x8h7_ui"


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

    try:
        fd = os.open(DEVICE, os.O_RDWR | os.O_NONBLOCK)
    except OSError as exc:
        print(f"relay: cannot open {DEVICE}: {exc}", file=sys.stderr)
        return 2

    try:
        try:
            os.write(fd, payload)
        except OSError as exc:
            print(f"relay: write failed: {exc}", file=sys.stderr)
            return 2

        # Collect for the whole window rather than stopping at the first
        # chunk: a reply can arrive split across exchanges, and returning
        # half of it would look like a corrupt frame rather than a slow one.
        got = bytearray()
        remaining = timeout
        while remaining > 0:
            step = 0.25 if remaining > 0.25 else remaining
            r, _, _ = select.select([fd], [], [], step)
            remaining -= step
            if not r:
                if got:
                    break   # it went quiet after sending something
                continue
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            except OSError as exc:
                print(f"relay: read failed: {exc}", file=sys.stderr)
                break
            if chunk:
                got += chunk

        if not got:
            print(f"relay: nothing within {timeout}s", file=sys.stderr)
            return 3

        print(got.hex())
        return 0
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
