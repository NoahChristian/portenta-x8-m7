#!/usr/bin/env python3
"""Measure the link's actual bit rate by sweeping payload size. Runs ON the board.

SPDX-License-Identifier: MIT

WHY A SWEEP AND NOT A READING. `spi-max-frequency` in the device tree is a
ceiling the controller rounds DOWN from, not a rate. This board's ecspi3 root
clock is 50 MHz, so the achievable serial clocks are 50/n MHz - 50, 25, 16.67,
12.5, 10, 8.33 and so on. A tree asking for 20 MHz would therefore run at
16.67. Reading the ceiling tells you what was requested; only timing tells you
what happens.

THE METHOD. Each exchange costs a fixed part - interrupt, setup, the driver's
own work - plus a part proportional to the bytes clocked. Time one exchange at
several payload sizes and that is a straight line:

    time_per_transfer = fixed + bytes / bitrate

The SLOPE is one over the bit rate, and the INTERCEPT is the fixed cost. A
single payload size cannot separate them, which is why the earlier cadence
measurement in docs/MEASURED.md could not answer this: it used bridged
converter reads, which are all one size.

WHAT IT DRIVES. The generic byte pipe, which takes up to 1024 bytes per write
and is the only channel here whose payload size the caller chooses. It needs
root. Nothing has to answer: the question is how long the bytes take to
cross, not what comes back.

WHAT IT READS. The kernel's own SPI controller statistics rather than a
wall-clock guess at what happened:

    bytes, transfers     cumulative, so deltas
    transfer_bytes_histo_*   which sizes actually went out

The histogram is what makes this trustworthy. If a requested 512-byte write
turns into two 256-byte transfers, the mean size computed from bytes over
transfers would still look right while the per-transfer time was measuring
something else entirely. The buckets show it.
"""

import os
import sys
import time

STATS = "/sys/class/spi_master/spi2/statistics"
PIPE = "/dev/x8h7_ui"

SIZES = [4, 8, 16, 32, 64, 128, 256, 512, 1016]
WRITES_PER_SIZE = 400


def read_int(path):
    with open(path) as fh:
        return int(fh.read().strip())


def snapshot():
    snap = {
        "t": time.monotonic(),
        "bytes": read_int(f"{STATS}/bytes"),
        "transfers": read_int(f"{STATS}/transfers"),
        "errors": read_int(f"{STATS}/errors"),
        "timedout": read_int(f"{STATS}/timedout"),
        "split": read_int(f"{STATS}/transfers_split_maxsize"),
        "histo": {},
    }
    for name in os.listdir(STATS):
        if name.startswith("transfer_bytes_histo_"):
            snap["histo"][name[len("transfer_bytes_histo_"):]] = \
                read_int(f"{STATS}/{name}")
    return snap


def main():
    if os.geteuid() != 0:
        print("clocksweep: needs root - the byte pipe is root-only", file=sys.stderr)
        return 2
    if not os.path.exists(PIPE):
        print(f"clocksweep: {PIPE} is absent", file=sys.stderr)
        return 2

    root_clk = None
    try:
        with open("/sys/kernel/debug/clk/clk_summary") as fh:
            for line in fh:
                if "ecspi3_root_clk" in line:
                    root_clk = int(line.split()[4])
                    break
    except OSError:
        pass

    print("# link bit-rate sweep")
    print(f"# ecspi3 root clock: {root_clk if root_clk else 'unreadable'} Hz")
    print(f"# writes per size:   {WRITES_PER_SIZE}")
    print("#")
    print("# size   transfers    dbytes   wall_s   us/xfer   bytes/xfer    MB/s")

    rows = []
    for size in SIZES:
        payload = bytes((i & 0xFF) for i in range(size))

        # Warm up so the first sample does not carry one-off costs.
        with open(PIPE, "wb", buffering=0) as fh:
            for _ in range(20):
                fh.write(payload)

        before = snapshot()
        with open(PIPE, "wb", buffering=0) as fh:
            for _ in range(WRITES_PER_SIZE):
                fh.write(payload)
        after = snapshot()

        d_t = after["t"] - before["t"]
        d_x = after["transfers"] - before["transfers"]
        d_b = after["bytes"] - before["bytes"]
        if d_x <= 0:
            print(f"  {size:5d}   NO TRANSFERS - the write did not reach the bus")
            continue

        us = d_t / d_x * 1e6
        per = d_b / d_x
        mbs = d_b / d_t / 1e6
        print(f"  {size:5d}   {d_x:9d} {d_b:9d}  {d_t:7.3f}  {us:8.1f}   "
              f"{per:10.1f}  {mbs:6.3f}")
        rows.append((per, us, size))

        for name in sorted(after["histo"]):
            delta = after["histo"][name] - before["histo"].get(name, 0)
            if delta:
                print(f"            bucket {name:<14} {delta}")
        if after["split"] != before["split"]:
            print(f"            SPLIT by maxsize: "
                  f"{after['split'] - before['split']}")
        if after["errors"] != before["errors"] or \
           after["timedout"] != before["timedout"]:
            print(f"            ERRORS {after['errors'] - before['errors']} "
                  f"TIMEOUTS {after['timedout'] - before['timedout']}")

    # Least squares on time-per-transfer against bytes-per-transfer. The slope
    # is one over the bit rate; the intercept is the fixed cost per exchange.
    if len(rows) >= 2:
        n = len(rows)
        sx = sum(r[0] for r in rows)
        sy = sum(r[1] for r in rows)
        sxx = sum(r[0] * r[0] for r in rows)
        sxy = sum(r[0] * r[1] for r in rows)
        denom = n * sxx - sx * sx
        if denom != 0:
            slope = (n * sxy - sx * sy) / denom      # us per byte
            intercept = (sy - slope * sx) / n        # us fixed
            print()
            print("# fit: us_per_transfer = fixed + bytes * slope")
            print(f"#   fixed cost     {intercept:8.1f} us per exchange")
            print(f"#   slope          {slope:8.4f} us per byte")
            if slope > 0:
                bps = 8.0 / (slope * 1e-6)
                print(f"#   implied clock  {bps/1e6:8.2f} MHz "
                      f"({bps/8e6:.3f} MB/s on the wire)")
                if root_clk:
                    print(f"#   nearest 50/n   ", end="")
                    best = min(range(1, 17),
                               key=lambda k: abs(root_clk / k - bps))
                    print(f"{root_clk/best/1e6:.2f} MHz  (n={best})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
