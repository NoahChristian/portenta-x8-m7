#!/usr/bin/env python3
"""Make the driver reject a header it already knows is invalid. No root.

SPDX-License-Identifier: MIT

    fix_x8h7_header_check.py [--check] [--revert]

WHAT IS WRONG. The receive path acts on the header without validating it:

    hdr = (x8h7_pkthdr_t*)spidev->x8h7_rxb;
    // @TODO: Add control
    if (hdr->size) {
        ... pkt_parse(spidev);
    }

The protocol defines `checksum = size XOR 0x5555`, and the driver ALREADY
computes that - but only inside pkt_dump, which exists under #ifdef DEBUG and
only prints. So the knowledge is present and unused. Measured on hardware,
every exchange logs:

    Parse: Header size 65535 FFFF, checksum FFFF ERROR

It says ERROR and parses anyway, because the `@TODO` is where the rejection
should have been.

WHY 0xFFFF, AND WHY IT MATTERS. When the coprocessor does not drive the bus,
the master clocks an idle line held high by its pull-ups and reads 0xFF in
every byte. The first four become size 0xFFFF, checksum 0xFFFF. Both are
nonsense - 0xFFFF XOR 0x5555 is 0xAAAA, and a 65535-byte payload cannot
arrive in a 256-byte buffer - and the driver proceeds on both. So a peer that
sends nothing is reported as a peer that sent 64 KB, and the fault was
described for months as "the master rejects the coprocessor's header" when
the coprocessor had not transmitted at all.

WHAT THIS CHANGES. Two tests, in the order that makes the reason legible:

  - the checksum, which proves the header was framed by something that knows
    the protocol rather than sampled off an idle wire
  - the length against the space the packet header leaves, which is 252

CORRECTED 2026-11-25, AFTER READING THE DRIVER RATHER THAN A SYMPTOM. The
length test compared hdr->size against X8H7_PKT_SIZE, and that is the wrong
limit by four bytes. X8H7_PKT_SIZE is BUF_SIZE - 8, subtracting the packet
header and one subframe header, so it bounds ONE SUBFRAME'S PAYLOAD at 248.
hdr->size counts the subframe headers as well, so a frame carrying a single
maximal subframe declares 252 and the old test would have discarded it and
counted it against the peer. The driver source was absent while this was
written - rm_work removes it - and 248 was taken from the plan rather than
read. It is now kept unpacked; see docs/MEASURED.md and .gitignore.

A header failing either is counted and reported, and NOT parsed. The
unresponsive case then reads as what it is: nothing received.

AND WHAT IT DELIBERATELY DOES NOT CHANGE. The handshake. Both handshake
lines run from the coprocessor to this processor - the interrupt on PC1, and
flow-ctrl on PE5, which Linux requests as an input - and there is no line in
the other direction at all. So this processor cannot ask for data; it can
only clock the bus and hope the far side was already armed. Gating
transmission on flow-ctrl would require knowing what it means, and it is
read as asserted while the coprocessor sits idle, which is consistent with
either "ready" or "busy". Guessing its sense wrongly would hold the driver
off the bus permanently, so no exchange would be attempted at all and the
counters below would stay at zero while the link looked quiet.

AND ITS VALUE IS NOT READ HERE EITHER, which cost two reboots to learn. The
first version of this patch logged the flow control line alongside each
rejected header, by calling gpiod_get_value_cansleep() in that message. The
receive path runs from the THREADED INTERRUPT HANDLER OF GPIO1_IO9, and the
flow control line is GPIO1_IO14 - the same gpiochip. Reading a line from the
chip whose interrupt is being serviced deadlocked on that chip's own lock:
insmod blocked, and about sixteen seconds later the watchdog reset the board.
Twice, because the first time the evidence went down with the kernel.

So the rejection path now touches nothing outside the buffer it was handed.
If the flow control line is ever worth sampling, it has to be read from a
context that is not inside the handler - a sysfs attribute or a work item -
and not as a convenience inside a log message.

THIS IS A LOCAL PATCH TO A FETCHED LAYER. `repo sync` reverts it. The edit is
made in the source tree and the patch is then generated with git, rather than
written by hand - two hand-written patches in this project failed on hunk
arithmetic before that lesson took.
"""

import argparse
import io
import os
import sys

SRC = os.path.expanduser(
    "~/lmp/build/tmp-lmp_base/work/portenta_x8-lmp-linux/x8h7/0.1-r1/git/"
    "x8h7_drv.c")

OLD = """  hdr = (x8h7_pkthdr_t*)spidev->x8h7_rxb;
  // @TODO: Add control
  if (hdr->size) {
    if (x8h7_dbg) {
      x8h7_dbg(x8h7_dbg_priv, spidev->x8h7_rxb, hdr->size);
    } else {
      pkt_parse(spidev);
    }
  }
"""

NEW = """  hdr = (x8h7_pkthdr_t*)spidev->x8h7_rxb;
  /* Validate the header before acting on it.
   *
   * An unresponsive peer leaves the bus pulled high, so the master clocks
   * 0xFF into every byte and reads size 0xFFFF, checksum 0xFFFF. Acting on
   * that turns "nothing was received" into "a 64 KB packet arrived", which
   * is the difference between a diagnosable silence and a corrupt parse.
   *
   * The protocol defines checksum = size XOR 0x5555, so a header that fails
   * it was not framed by the peer. The length is checked separately against
   * the buffer, because a correct checksum over an absurd length is still
   * not something this buffer can hold.
   */
  if (hdr->size) {
    if ((uint16_t)(hdr->size ^ 0x5555) != hdr->checksum) {
      spidev->rx_bad_checksum++;
      printk_ratelimited(KERN_WARNING
        "x8h7: header checksum %04X does not match size %u (expected %04X)"
        ", discarded (%lu so far)\\n",
        hdr->checksum, hdr->size, (uint16_t)(hdr->size ^ 0x5555),
        spidev->rx_bad_checksum);
    } else if (hdr->size > (X8H7_BUF_SIZE - sizeof(x8h7_pkthdr_t))) {
      /* NOT X8H7_PKT_SIZE. That is BUF_SIZE - 8, which subtracts the packet
       * header AND one subframe header, so it bounds a single subframe's
       * payload - and hdr->size counts the subframe headers too. The largest
       * legal frame therefore carries hdr->size == 252, and comparing it
       * against 248 rejects that frame and credits the loss to the peer.
       */
      spidev->rx_oversize++;
      printk_ratelimited(KERN_WARNING
        "x8h7: header claims %u bytes, buffer holds %u, discarded"
        " (%lu so far)\\n",
        hdr->size,
        (unsigned)(X8H7_BUF_SIZE - sizeof(x8h7_pkthdr_t)),
        spidev->rx_oversize);
    } else if (x8h7_dbg) {
      x8h7_dbg(x8h7_dbg_priv, spidev->x8h7_rxb, hdr->size);
    } else {
      pkt_parse(spidev);
    }
  }
"""

# The counters live beside the flow control handle in the private struct.
OLD_STRUCT = """  u16                 fixed_length;
  struct gpio_desc   *flow_ctrl_gpio;
};
"""

NEW_STRUCT = """  u16                 fixed_length;
  struct gpio_desc   *flow_ctrl_gpio;
  /* Rejected headers, by reason. A silent peer shows up here rather than
   * as a corrupt parse, which is the point of the checks in x8h7_pkt_send.
   */
  unsigned long       rx_bad_checksum;
  unsigned long       rx_oversize;
};
"""

EDITS = [(OLD_STRUCT, NEW_STRUCT), (OLD, NEW)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    ap.add_argument("--revert", action="store_true",
                    help="put the original text back")
    args = ap.parse_args()

    if not os.path.isfile(SRC):
        print("missing source: %s" % SRC, file=sys.stderr)
        print("run `bitbake -c unpack x8h7` first", file=sys.stderr)
        return 2

    text = io.open(SRC, encoding="utf-8", errors="replace").read()

    pairs = [(b, a) for a, b in EDITS] if args.revert else EDITS
    direction = "revert" if args.revert else "apply"

    # Idempotence and ordering both matter: refuse unless every edit can be
    # made exactly once, so a partial application is impossible.
    for old, new in pairs:
        n = text.count(old)
        if n == 0:
            if text.count(new):
                print("already %sed" % ("revert" if args.revert else "appli"))
                return 0
            print("cannot %s: anchor text not found" % direction,
                  file=sys.stderr)
            print("  looked for: %s" % old.splitlines()[0].strip(),
                  file=sys.stderr)
            return 1
        if n != 1:
            print("anchor appears %d times, need exactly 1" % n,
                  file=sys.stderr)
            return 1

    if args.check:
        print("source: %s" % SRC)
        print("would %s %d edit(s): the header checks and the counters"
              % (direction, len(pairs)))
        return 0

    for old, new in pairs:
        text = text.replace(old, new, 1)

    io.open(SRC, "w", encoding="utf-8", newline="").write(text)
    print("%sed the header validation" % ("revert" if args.revert else "appli"))
    print()
    print("Now generate the patch from git rather than writing one by hand:")
    print("    git -C <source> diff > 0001-validate-the-received-header.patch")
    return 0


if __name__ == "__main__":
    sys.exit(main())
