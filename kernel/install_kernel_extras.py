#!/usr/bin/env python3
"""Put this repository's kernel patch and configuration fragments into the
build layer, and wire them into the kernel's append. Runs in WSL2, no root.

SPDX-License-Identifier: MIT

    install_kernel_extras.py [--check] [--layer DIR]

WHAT IT INSTALLS, each from the tracked copy so what is built is what is
committed:

    kernel/spi-imx/0002-burst-one-dma-refill-at-a-time-when-asked.patch
    kernel/tracing/portenta-x8-tracing.cfg
    kernel/pstore/portenta-x8-pstore.cfg
    kernel/cpufreq/portenta-x8-cpufreq.cfg

into the directory the append's FILESEXTRAPATHS names, and adds each one to
the `SRC_URI:append:portenta-x8` block of
`linux-lmp-fslc-imx-xeno4_%.bbappend` if it is not already there.

AND IT WIRES ONE VENDOR FILE without copying it:
`DVFS-0001-Add_400MHz_200MHz_100MHz.patch`, already in that directory and
listed for the vendor's standard kernel but not for this one. It adds the
speed table's points below 1.2 GHz.

AND IT TAKES RETIRED FILES OUT of that block. `0001`, the chip-select hold,
cannot work on this controller and both patches edit the same function, so
leaving it listed would build a kernel carrying a dead option beside the
live one. Only the `file://` line is removed; the file stays in the layer
directory, where nothing reads it unless it is listed.

WHY A SCRIPT. The tracing fragment was wired in by hand on 2026-11-29, which
left the append's only record of it on the build host. A second hand edit
would make two, and a third person rebuilding from the repository would get a
kernel without either and no message saying so.

IT REFUSES rather than guesses when the append does not have the shape it
expects - one `SRC_URI:append:portenta-x8 = " \\` opening, closed by a line
holding a lone `"`. Editing a block it could not find would add the files
somewhere bitbake never reads them, and the build would report success on a
kernel that has neither change.

`--check` changes nothing and exits 1 if anything is missing or differs.
"""

import argparse
import filecmp
import os
import shutil
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

FILES = [
    "kernel/spi-imx/0002-burst-one-dma-refill-at-a-time-when-asked.patch",
    "kernel/tracing/portenta-x8-tracing.cfg",
    "kernel/pstore/portenta-x8-pstore.cfg",
    "kernel/cpufreq/portenta-x8-cpufreq.cfg",
]

# The vendor's own files, already in the layer directory and listed for their
# standard kernel but not for this one. Wired, never copied: the layer is
# where they come from. The speed table's lower points, 100 MHz to 1.0 GHz;
# see kernel/cpufreq/portenta-x8-cpufreq.cfg.
VENDOR = [
    "DVFS-0001-Add_400MHz_200MHz_100MHz.patch",
]

# Listed in the block once and to be removed from it.
RETIRED = [
    "0001-hold-chip-select-asserted-across-bursts-when-asked.patch",
]

APPEND = "recipes-kernel/linux/linux-lmp-fslc-imx-xeno4_%.bbappend"
# The append prepends `${THISDIR}/linux-lmp-fslc-imx:`, and the fetcher
# searches the machine override directory inside it first.
FILESDIR = "recipes-kernel/linux/linux-lmp-fslc-imx/portenta-x8"
OPEN = 'SRC_URI:append:portenta-x8 = " \\'


def find_block(lines):
    """Return (open index, close index) of the portenta-x8 SRC_URI block."""
    opens = [i for i, s in enumerate(lines) if s.rstrip("\n") == OPEN]
    if len(opens) != 1:
        return None
    for j in range(opens[0] + 1, len(lines)):
        if lines[j].strip() == '"':
            return opens[0], j
    return None


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report only; exit 1 if anything is missing")
    ap.add_argument("--layer", default=os.path.expanduser(
        "~/lmp/layers/meta-partner-arduino"))
    args = ap.parse_args(argv[1:])

    append = os.path.join(args.layer, APPEND)
    filesdir = os.path.join(args.layer, FILESDIR)
    for path in (append, filesdir):
        if not os.path.exists(path):
            print(f"REFUSING: not found: {path}")
            return 2

    with open(append, encoding="utf-8") as fh:
        lines = fh.readlines()
    block = find_block(lines)
    if block is None:
        print(f"REFUSING: {append} has no single portenta-x8 SRC_URI block "
              f"opened by {OPEN!r} and closed by a lone quote")
        return 2
    start, end = block
    listed = {s.strip().rstrip("\\").strip() for s in lines[start + 1:end]}

    missing = 0
    to_add = []
    for rel in FILES:
        src = os.path.join(REPO, rel)
        name = os.path.basename(rel)
        dst = os.path.join(filesdir, name)
        if not os.path.isfile(src):
            print(f"REFUSING: tracked file absent: {rel}")
            return 2
        same = os.path.isfile(dst) and filecmp.cmp(src, dst, shallow=False)
        uri = f"file://{name}"
        wired = uri in listed
        print(f"{'same' if same else 'DIFFERS':8} "
              f"{'wired' if wired else 'NOT WIRED':10} {name}")
        if not same:
            missing += 1
            if not args.check:
                shutil.copyfile(src, dst)
                print(f"         copied into {filesdir}")
        if not wired:
            missing += 1
            to_add.append(f"  {uri} \\\n")

    for name in VENDOR:
        if not os.path.isfile(os.path.join(filesdir, name)):
            print(f"REFUSING: vendor file absent from {filesdir}: {name}")
            return 2
        wired = f"file://{name}" in listed
        print(f"{'vendor':8} {'wired' if wired else 'NOT WIRED':10} {name}")
        if not wired:
            missing += 1
            to_add.append(f"  file://{name} \\\n")

    retired_at = [i for i in range(start + 1, end)
                  if lines[i].strip().rstrip("\\").strip()
                  in {f"file://{n}" for n in RETIRED}]
    for i in retired_at:
        print(f"{'RETIRED':8} {'STILL WIRED':10} "
              f"{lines[i].strip().rstrip(chr(92)).strip()[7:]}")
        missing += 1

    if (to_add or retired_at) and not args.check:
        # Remove first, from the bottom, so earlier indices stay valid;
        # the block's closing line moves up by one for each removal.
        for i in sorted(retired_at, reverse=True):
            del lines[i]
        end -= len(retired_at)
        lines[end:end] = to_add
        with open(append, "w", encoding="utf-8", newline="\n") as fh:
            fh.writelines(lines)
        print(f"         added {len(to_add)}, removed {len(retired_at)} "
              f"line(s) in {append}")

    if args.check:
        return 1 if missing else 0

    # Read it back, so a write that did not land cannot report success.
    with open(append, encoding="utf-8") as fh:
        back = fh.readlines()
    block = find_block(back)
    if block is None:
        print("FAILED: the block is not readable after writing")
        return 1
    listed = {s.strip().rstrip("\\").strip()
              for s in back[block[0] + 1:block[1]]}
    absent = [n for n in [os.path.basename(r) for r in FILES] + VENDOR
              if f"file://{n}" not in listed]
    if absent:
        print(f"FAILED: still not wired after writing: {absent}")
        return 1
    lingering = [n for n in RETIRED if f"file://{n}" in listed]
    if lingering:
        print(f"FAILED: retired but still wired after writing: {lingering}")
        return 1
    print("all wired")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
