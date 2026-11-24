#!/usr/bin/env python3
"""Check that the two cores' inter-core channel actually lines up.

SPDX-License-Identifier: MIT

WHY THIS EXISTS. The shared region is crossed between the two cores: what one
transmits into is what the other receives from. Get the crossing backwards and
everything still works right up to the point of use - both device trees
compile, both images link, both flash, and then each core waits for a doorbell
the other one is not ringing. There is no error message anywhere in that
sequence.

So the agreement between the two cores is checked here, against the DEVICE
TREES THE BUILD ACTUALLY GENERATED rather than against the board files that
were written. Those are not the same claim: an application overlay can
redefine any of this, and then the board file says one thing while the image
contains another.

WHAT IS CHECKED

  1. This core's transmit region is the other core's receive region, by
     address, both ways.
  2. The doorbell this core rings to transmit is the one the other core
     listens on to receive, both ways.
  3. The two regions do not overlap, which would have each core's outgoing
     bytes land on top of the other's.
  4. Both regions are marked uncached on the core that has a cache. Without
     it a write can sit in that core's cache while the other core reads the
     stale memory underneath.

Run it after building both images:

    python tools/ipccheck.py build/m7 build/m4

Exit 0 if the two agree, 1 if they do not, 2 if a tree could not be read -
never 0 for a tree it did not manage to parse.
"""

import re
import sys
from pathlib import Path

#
# The uncached attribute AS IT REACHES THE GENERATED TREE, which is a number
# rather than the name written in the board file. The device tree is run
# through the C preprocessor first, so searching the generated tree for
# "ATTR_MPU_RAM_NOCACHE" finds nothing no matter how the board is wired - an
# earlier version of this checker did exactly that and reported a correctly
# configured pair as broken.
#
# Derived, not guessed:
#   ATTR_MPU_RAM_NOCACHE   = BIT(1)  memory-attr-arm.h:44
#   DT_MEM_ARM(x)          = x << DT_MEM_ARCH_ATTR_SHIFT   memory-attr-arm.h:41
#   DT_MEM_ARCH_ATTR_SHIFT = 20      memory-attr.h:112
# so DT_MEM_ARM(ATTR_MPU_RAM_NOCACHE) = 2 << 20 = 0x200000.
#
# If a Zephyr release changes the shift, this check starts firing on a correct
# tree - loud and one line to cure, rather than passing a tree that is wrong.
NOCACHE_BIT = 2 << 20
NOCACHE_NAME = "ATTR_MPU_RAM_NOCACHE"


class TreeError(Exception):
    pass


def read_tree(build_dir):
    """Pull the channel's wiring out of one generated device tree."""
    path = Path(build_dir) / "zephyr" / "zephyr.dts"
    if not path.is_file():
        raise TreeError(f"no generated device tree at {path}")
    text = path.read_text(encoding="utf-8", errors="replace")

    out = {"path": path}

    # The ipc0 node, as the build generated it.
    node = re.search(r"\bipc0:\s*ipc0\s*\{(.*?)\n\t\};", text, re.S)
    if node is None:
        raise TreeError(f"{path}: no ipc0 node - is the channel enabled?")
    body = node.group(1)

    for which in ("tx", "rx"):
        m = re.search(rf"{which}-region\s*=\s*<\s*&(\w+)\s*>", body)
        if m is None:
            raise TreeError(f"{path}: ipc0 has no {which}-region")
        out[f"{which}_label"] = m.group(1)

    # mboxes = < &mailbox A >, < &mailbox B >  -- tx first, then rx, matching
    # mbox-names. Read the names rather than assuming the order.
    chans = re.findall(r"&mailbox\s+(0x[0-9a-fA-F]+|\d+)", body)
    names = re.findall(r'"(\w+)"', re.search(
        r"mbox-names\s*=\s*([^;]*);", body).group(1)) if "mbox-names" in body else []
    if len(chans) < 2:
        raise TreeError(f"{path}: ipc0 names {len(chans)} doorbell(s), expected 2")
    if len(names) >= 2:
        for name, chan in zip(names, chans):
            if name in ("tx", "rx"):
                out[f"{name}_mbox"] = int(chan, 0)
    else:
        out["tx_mbox"], out["rx_mbox"] = int(chans[0], 0), int(chans[1], 0)
    for which in ("tx", "rx"):
        if f"{which}_mbox" not in out:
            raise TreeError(f"{path}: ipc0 has no {which} doorbell")

    # Each region's address and cache attribute, found by its label.
    for which in ("tx", "rx"):
        label = out[f"{which}_label"]
        m = re.search(rf"\b{re.escape(label)}:\s*memory@([0-9a-fA-F]+)\s*\{{(.*?)\n\t\}};",
                      text, re.S)
        if m is None:
            raise TreeError(f"{path}: region '{label}' is referenced but not defined")
        out[f"{which}_addr"] = int(m.group(1), 16)
        region = m.group(2)
        size = re.search(r"reg\s*=\s*<\s*0x[0-9a-fA-F]+\s+(0x[0-9a-fA-F]+|\d+)\s*>", region)
        out[f"{which}_size"] = int(size.group(1), 0) if size else None
        attr = re.search(r"zephyr,memory-attr\s*=\s*<\s*(0x[0-9a-fA-F]+|\d+)\s*>",
                         region)
        if attr is None:
            out[f"{which}_nocache"] = False
        else:
            out[f"{which}_nocache"] = bool(int(attr.group(1), 0) & NOCACHE_BIT)

    return out


def overlaps(a_addr, a_size, b_addr, b_size):
    if a_size is None or b_size is None:
        return False
    return a_addr < b_addr + b_size and b_addr < a_addr + a_size


def main(argv):
    if len(argv) != 3:
        print(f"usage: {Path(argv[0]).name} <m7 build dir> <m4 build dir>",
              file=sys.stderr)
        return 2

    try:
        m7 = read_tree(argv[1])
        m4 = read_tree(argv[2])
    except TreeError as exc:
        # A tree that could not be read is NOT a pass. Exit 2, distinct from
        # the disagreement exit, so a caller can tell "they disagree" from
        # "nothing was compared".
        print(f"ipccheck: {exc}", file=sys.stderr)
        return 2

    problems = []

    # 1. The crossing, both directions.
    if m7["tx_addr"] != m4["rx_addr"]:
        problems.append(
            f"the M7 transmits at 0x{m7['tx_addr']:08X} but the M4 receives at "
            f"0x{m4['rx_addr']:08X} - the M4 will never see a message")
    if m4["tx_addr"] != m7["rx_addr"]:
        problems.append(
            f"the M4 transmits at 0x{m4['tx_addr']:08X} but the M7 receives at "
            f"0x{m7['rx_addr']:08X} - the M7 will never see a reply")

    # 2. The doorbells, both directions.
    if m7["tx_mbox"] != m4["rx_mbox"]:
        problems.append(
            f"the M7 rings doorbell {m7['tx_mbox']} but the M4 listens on "
            f"{m4['rx_mbox']} - the M4 is never woken")
    if m4["tx_mbox"] != m7["rx_mbox"]:
        problems.append(
            f"the M4 rings doorbell {m4['tx_mbox']} but the M7 listens on "
            f"{m7['rx_mbox']} - the M7 is never woken")

    # 3. The two directions must not share memory.
    if overlaps(m7["tx_addr"], m7["tx_size"], m7["rx_addr"], m7["rx_size"]):
        problems.append(
            f"the two directions overlap: transmit 0x{m7['tx_addr']:08X}"
            f"+0x{m7['tx_size']:X}, receive 0x{m7['rx_addr']:08X}"
            f"+0x{m7['rx_size']:X} - each core's output lands on the other's")

    # 4. Uncached, on the core that has a cache.
    for which in ("tx", "rx"):
        if not m7[f"{which}_nocache"]:
            problems.append(
                f"the M7's {which} region is not marked {NOCACHE_NAME} - the M7 "
                f"has a data cache, so a write can sit in it while the M4 reads "
                f"the stale memory underneath")

    for line in (f"  M7  tx 0x{m7['tx_addr']:08X} bell {m7['tx_mbox']}   "
                 f"rx 0x{m7['rx_addr']:08X} bell {m7['rx_mbox']}",
                 f"  M4  tx 0x{m4['tx_addr']:08X} bell {m4['tx_mbox']}   "
                 f"rx 0x{m4['rx_addr']:08X} bell {m4['rx_mbox']}"):
        print(line)

    if problems:
        print(f"\nipccheck: {len(problems)} disagreement(s) between the two cores:")
        for p in problems:
            print(f"  - {p}")
        return 1

    print("\nipccheck: the two cores agree - regions crossed, doorbells crossed, "
          "no overlap, uncached")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
