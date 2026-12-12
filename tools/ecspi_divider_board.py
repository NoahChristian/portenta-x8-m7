#!/usr/bin/env python3
"""Read the serial clock divider out of the ECSPI3 controller. Runs ON the board.

SPDX-License-Identifier: MIT

usage: ecspi_divider_board.py [path to regpeek]    (default /tmp/regpeek)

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

THE REGISTERS ARE READ BY tools/regpeek.c, built static for the board. A
device register has to be mapped: on arm64 a read() of /dev/mem reaches only
RAM and fails on a register with "Bad address", whatever the kernel's devmem
settings, and this board's Python has no `mmap` module to map it with. The
root clock comes from debugfs, which is mounted here if it is not already.
"""

import os
import subprocess
import sys

ECSPI3_BASE = 0x30840000
CONREG = 0x08
PERIODREG = 0x1C
CLK = "/sys/kernel/debug/clk/ecspi3_root_clk/clk_rate"


def root_clock():
    """The controller's module clock in Hz, or None if debugfs cannot say."""
    if not os.path.exists(CLK):
        subprocess.run(["mount", "-t", "debugfs", "none", "/sys/kernel/debug"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       stdin=subprocess.DEVNULL)
    try:
        with open(CLK) as fh:
            return int(fh.read().strip())
    except (OSError, ValueError):
        return None


def read_regs(peek, offsets):
    """Read 32-bit registers at ECSPI3_BASE + each offset with regpeek."""
    addrs = ["%x" % (ECSPI3_BASE + o) for o in offsets]
    out = subprocess.run([peek] + addrs, stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         universal_newlines=True)
    if out.returncode != 0:
        raise OSError(out.stderr.strip() or "regpeek exited %d" % out.returncode)
    values = {}
    for line in out.stdout.split("\n"):
        parts = line.split()
        if len(parts) == 2:
            values[int(parts[0], 16)] = int(parts[1], 16)
    try:
        return [values[ECSPI3_BASE + o] for o in offsets]
    except KeyError as exc:
        raise OSError("regpeek did not report 0x%08X" % exc.args[0])


def main():
    if os.geteuid() != 0:
        print("needs root to map the controller's registers", file=sys.stderr)
        return 2
    peek = sys.argv[1] if len(sys.argv) > 1 else "/tmp/regpeek"
    if not os.access(peek, os.X_OK):
        print(f"no regpeek at {peek}: build tools/regpeek.c for the board "
              "and copy it there, or name its path", file=sys.stderr)
        return 2

    try:
        conreg, periodreg = read_regs(peek, [CONREG, PERIODREG])
    except OSError as exc:
        print(f"cannot read 0x{ECSPI3_BASE:08X}: {exc}", file=sys.stderr)
        return 2
    root_clk = root_clock()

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
    else:
        print()
        print("root clock unknown (no debugfs), so no serial clock computed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
