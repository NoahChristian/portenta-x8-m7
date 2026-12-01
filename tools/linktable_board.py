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
  payload bytes   what the byte pipe actually carried. That device clamps a
                  single write to 1024 bytes (X8H7_UI_DATA_MAX in
                  x8h7_ui.c), so above a 1024-byte exchange the rest of the
                  wire is padding and the two figures separate. The gap is a
                  property of that channel, not of the link.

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
import time

PARAM = "/sys/module/x8h7_drv/parameters"
STATS = "/sys/class/spi_master/spi2/statistics"
PIPE = "/dev/x8h7_ui"

# The byte pipe clamps one write to this, whatever the exchange length
# (X8H7_UI_DATA_MAX in x8h7_ui.c).
PIPE_MAX = 1024

# How much a single write may carry at a given exchange length. The driver
# packs a subframe only while
#
#     frame_so_far + 4 + size  <  exchange_bytes - 4
#
# so a write has to be at most `exchange_bytes - 9` or it is never packed.
#
# A WRITE THAT IS TOO LARGE IS DROPPED WITH NO ERROR ANYWHERE THE CALLER CAN
# SEE IT. The pipe's write handler passes the buffer on and returns the count
# it accepted without consulting the result, so the packet is discarded inside
# the driver, the write reports success, and no exchange happens. The first
# run of this script asked for 1024 bytes at a 256-byte exchange and reported
# "no transfers", which is true and says nothing about why.
def write_len(size):
    return max(1, min(PIPE_MAX, size - 9))

# A point runs for about this long, so a slow clock at the ceiling does not
# take minutes and a fast clock at 256 bytes still gets enough transfers to
# average. The count is derived from a short calibration rather than fixed,
# because one transfer spans four orders of magnitude across this table.
TARGET_SECONDS = 1.5
MIN_WRITES = 24
MAX_WRITES = 20000

# Where the clock is left between points and at the end: measured clean over
# 2850 exchanges, so it is the rate at which the host can still command the
# length it needs for the next group.
SAFE_HZ = 25000000


def read_int(path):
    with open(path) as fh:
        return int(fh.read().strip())


def write_param(name, value):
    with open("%s/%s" % (PARAM, name), "w") as fh:
        fh.write("%d" % value)


def snapshot():
    return {
        "t": time.monotonic(),
        "bytes": read_int("%s/bytes" % STATS),
        "transfers": read_int("%s/transfers" % STATS),
        "errors": read_int("%s/errors" % STATS),
        "timedout": read_int("%s/timedout" % STATS),
        "crc_checked": read_int("%s/crc_checked" % PARAM),
        "crc_errors": read_int("%s/crc_errors" % PARAM),
        "trx_n": read_int("%s/t_trx_n" % PARAM),
        "trx_sum": read_int("%s/t_trx_sum" % PARAM),
        "reverts": read_int("%s/size_reverts" % PARAM),
    }


def drive(payload, count):
    """Write the payload `count` times, each write one synchronous exchange."""
    with open(PIPE, "wb", buffering=0) as fh:
        for _ in range(count):
            fh.write(payload)


def calibrate(payload, seconds):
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
    """
    t0 = time.monotonic()
    drive(payload, 8)
    each = (time.monotonic() - t0) / 8.0
    if each <= 0:
        return MIN_WRITES
    n = int(seconds / each)
    return max(MIN_WRITES, min(MAX_WRITES, n))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--size", type=int, required=True,
                    help="the exchange length already in force on both ends")
    ap.add_argument("--clocks", required=True,
                    help="comma-separated requested link clocks in Hz")
    ap.add_argument("--seconds", type=float, default=TARGET_SECONDS)
    args = ap.parse_args()

    if os.geteuid() != 0:
        print("linktable: needs root - the byte pipe is root-only",
              file=sys.stderr)
        return 2
    for path in (PIPE, PARAM, STATS):
        if not os.path.exists(path):
            print("linktable: %s is absent" % path, file=sys.stderr)
            return 2

    seconds = args.seconds

    in_force = read_int("%s/exchange_bytes" % PARAM)
    if in_force != args.size:
        print("linktable: this end is at %d, not the %d it was told to "
              "measure; the host establishes the length and it has moved"
              % (in_force, args.size), file=sys.stderr)
        return 3

    clocks = [int(c) for c in args.clocks.split(",") if c.strip()]
    clocks.sort()

    pay_per = write_len(args.size)
    payload = bytes((i & 0xFF) for i in range(pay_per))
    wire_per = args.size + 2          # the check field rides on every exchange

    print("# size %d, wire %d bytes an exchange, one write carries %d"
          % (args.size, wire_per, pay_per))

    for hz in clocks:
        write_param("link_hz", hz)

        # Warm up at the new clock so the first timed write does not carry
        # the first-transfer cost of the change.
        try:
            drive(payload, 8)
        except OSError as exc:
            print("ROW %d %d aborted write_failed %s" % (args.size, hz, exc))
            write_param("link_hz", SAFE_HZ)
            break

        n = calibrate(payload, seconds)
        before = snapshot()
        try:
            drive(payload, n)
        except OSError as exc:
            print("ROW %d %d aborted write_failed %s" % (args.size, hz, exc))
            write_param("link_hz", SAFE_HZ)
            break
        after = snapshot()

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

        if d_x <= 0:
            print("ROW %d %d aborted no_transfers" % (args.size, hz))
            write_param("link_hz", SAFE_HZ)
            break

        # One line per point, every field named, so the host side parses
        # rather than guesses and nothing is computed twice.
        print("ROW %d %d writes=%d transfers=%d wall_s=%.6f wire_bytes=%d "
              "payload_bytes=%d trx_n=%d trx_ns=%d crc_checked=%d "
              "crc_errors=%d reverts=%d ctl_errors=%d ctl_timeouts=%d "
              "size_after=%d"
              % (args.size, hz, n, d_x, d_t, d_b, n * pay_per, d_trxn,
                 d_trxs, d_chk, d_err, d_rev, d_cerr, d_cto, still))

        write_param("link_hz", SAFE_HZ)

        if still != args.size:
            print("# the length moved to %d under this point, so anything "
                  "measured after it would be at that length instead; "
                  "stopping this group" % still)
            break

    write_param("link_hz", SAFE_HZ)
    print("# clock left at %d" % SAFE_HZ)
    return 0


if __name__ == "__main__":
    sys.exit(main())
