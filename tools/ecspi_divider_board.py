#!/usr/bin/env python3
"""Read the serial clock divider out of the ECSPI3 controller. Runs ON the board.

SPDX-License-Identifier: MIT

WHY. A payload sweep measures how long bytes take to cross, which is the
clock multiplied by whatever fraction of the time the clock is actually
running. Those two cannot be separated by timing alone: 4.5 Mbit/s of
throughput is equally consistent with a 4.17 MHz clock running continuously
and a 10 MHz clock idling 55% of the time between bytes.

The divider registers say which. The controller derives its serial clock from
the module clock by two dividers, and the result is arithmetic rather than a
measurement:

    SCK = root_clk / (PRE_DIVIDER + 1) / 2^POST_DIVIDER

CONREG, at offset 0x08 (i.MX 8M Mini reference manual, ECSPI chapter):

    [31:20] BURST_LENGTH      bits per burst, minus one
    [19:18] CHANNEL_SELECT
    [17:16] DRCTL
    [15:12] PRE_DIVIDER
    [11:8]  POST_DIVIDER
    [7:4]   CHANNEL_MODE      1 = controller, 0 = peripheral
    [3]     SMC
    [2]     XCH
    [1]     HT
    [0]     EN

READ-ONLY, and deliberately so. The bridge is live while this runs and the
peripherals Linux has are riding this controller. Nothing here writes.

POSITIONED READS RATHER THAN A MEMORY MAP. This board's Python has a trimmed
standard library with no `mmap` module - the same gap that cost it
`statistics` earlier - so registers are read with `os.pread`, which needs
nothing beyond the `os` module. The read is 4 bytes at a 4-byte aligned
offset, which is what a device register wants either way.
"""

import os
import struct
import sys

ECSPI3_BASE = 0x30840000
PAGE = 0x1000
CONREG = 0x08
PERIODREG = 0x1C


def main():
    if os.geteuid() != 0:
        print("needs root to map the controller's registers", file=sys.stderr)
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

    try:
        fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
    except OSError as exc:
        print(f"cannot open /dev/mem: {exc}", file=sys.stderr)
        return 2

    def reg(offset):
        raw = os.pread(fd, 4, ECSPI3_BASE + offset)
        if len(raw) != 4:
            raise OSError(f"short read at offset 0x{offset:02X}")
        return struct.unpack("<I", raw)[0]

    try:
        conreg = reg(CONREG)
        periodreg = reg(PERIODREG)
    except OSError as exc:
        os.close(fd)
        print(f"cannot read 0x{ECSPI3_BASE:08X}: {exc}", file=sys.stderr)
        return 2
    os.close(fd)

    pre = (conreg >> 12) & 0xF
    post = (conreg >> 8) & 0xF
    burst = ((conreg >> 20) & 0xFFF) + 1
    mode = (conreg >> 4) & 0xF
    enabled = conreg & 1

    print(f"CONREG      0x{conreg:08X}")
    print(f"PERIODREG   0x{periodreg:08X}")
    print(f"  enabled         {enabled}")
    print(f"  channel mode    {mode}  ({'controller' if mode else 'peripheral'})")
    print(f"  burst length    {burst} bits")
    print(f"  PRE_DIVIDER     {pre}   (divides by {pre + 1})")
    print(f"  POST_DIVIDER    {post}   (divides by {2 ** post})")

    # PERIODREG inserts idle clocks BETWEEN bursts, which is one of the two
    # things that would make a fast clock carry bytes slowly.
    wait = periodreg & 0x7FFF
    csrc = (periodreg >> 15) & 1
    print(f"  post-burst wait {wait} "
          f"{'(32.768 kHz clock)' if csrc else '(SPI clock)'}")

    if root_clk:
        sck = root_clk / (pre + 1) / (2 ** post)
        print()
        print(f"root clock      {root_clk/1e6:.3f} MHz")
        print(f"SERIAL CLOCK    {sck/1e6:.3f} MHz")
        print(f"  one byte at that rate costs {8 / sck * 1e6:.3f} us "
              f"of pure clocking")
    return 0


if __name__ == "__main__":
    sys.exit(main())
