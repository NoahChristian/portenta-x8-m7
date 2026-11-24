#!/usr/bin/env python3
"""Rebuild the two stale hunks in Arduino's u-boot patch. No root needed.

SPDX-License-Identifier: MIT

    fix_uboot_patch.py [--patch P] [--tree T] [--check]

THE FAILURE THIS FIXES.

    ERROR: u-boot-fio-imx-2023.04-r0 do_patch: Applying patch
        '0001-Added-Portenta-X8-hw-support-need-to-test.patch'
    Hunk #1 FAILED at 981.
    1 out of 1 hunk FAILED -- rejects in file arch/arm/dts/Makefile
    Hunk #2 FAILED at 344.
    1 out of 2 hunks FAILED -- rejects in file arch/arm/mach-imx/imx8m/Kconfig

WHY IT FAILS, AND WHY FUZZ WOULD NOT HELP. The patch was written against an
older u-boot. In `arch/arm/dts/Makefile` the context it expects is

        imx8mm-venice-gw7902.dtb \\
        imx8mm-verdin.dtb \\
        phycore-imx8mm.dtb \\

while the tree now reads

        imx8mm-venice-gw7902.dtb \\
        imx8mm-venice-gw7903.dtb \\      <- added upstream
        imx8mm-venice-gw7904.dtb \\      <- added upstream
        imx8mm-verdin-wifi-dev.dtb \\    <- renamed upstream
        phycore-imx8mm.dtb \\

The context did not merely MOVE, which `patch` can follow by searching; lines
inside the context window changed. Fuzz only forgives mismatches at a hunk's
edges, so it cannot rescue this.

WHAT IS ACTUALLY WANTED. Three pure insertions, no deletions:

  * `portenta-x8.dtb \\` in the ARCH_IMX8M device-tree list
  * a `config TARGET_PORTENTA_X8` stanza
  * `source "board/arduino/portenta-x8/Kconfig"` beside the other sources

Each is placed relative to a UNIQUE ANCHOR LINE found in the tree at the time
this runs, so the generated hunks carry whatever context the tree currently
has instead of what it had years ago.

THIS IS A LOCAL PATCH TO A FETCHED LAYER. `repo sync` will revert it, exactly
like the BitBake patches this project already carries. It is idempotent, so
re-running after a sync is the fix. A backup is written beside the original.

WHY NOT A BBAPPEND IN AN OWN LAYER. That is the better long-term answer and it
does not help here: the vendor patch fails before any appended step could run,
so the patch itself has to apply. Creating a layer to carry a corrected copy
of someone else's patch is worth doing when this stops being a bring-up.
"""

import argparse
import io
import os
import shutil
import sys
import time

MARKER = "PortentaX8_BringUp: hunk regenerated against the fetched tree"

# file, anchor line (exact, unique), lines to insert AFTER it
INSERTIONS = [
    (
        "arch/arm/dts/Makefile",
        "\tphycore-imx8mm.dtb \\",
        ["\tportenta-x8.dtb \\"],
    ),
    (
        "arch/arm/mach-imx/imx8m/Kconfig",
        'source "board/engicam/imx8mm/Kconfig"',
        ['source "board/arduino/portenta-x8/Kconfig"'],
    ),
]

# Inserted BEFORE its anchor, because a Kconfig stanza must not land inside
# the preceding one's help text.
INSERTIONS_BEFORE = [
    (
        "arch/arm/mach-imx/imx8m/Kconfig",
        "config TARGET_IMX8MN_EVK",
        [
            "config TARGET_PORTENTA_X8",
            '\tbool "imx8mm portenta x8 board"',
            "\tselect IMX8MM",
            "\tselect IMX8M_LPDDR4",
            "",
        ],
    ),
]

CONTEXT = 3


def build_hunk(srclines, anchor, inserted, before):
    """Return hunk text inserting `inserted` at `anchor`, or None."""
    hits = [i for i, l in enumerate(srclines) if l == anchor]
    if len(hits) != 1:
        return None, "anchor appears %d times (need exactly 1)" % len(hits)
    at = hits[0]

    # Insertion index in the ORIGINAL file.
    ins = at if before else at + 1

    lo = max(0, ins - CONTEXT)
    hi = min(len(srclines), ins + CONTEXT)

    body = []
    for k in range(lo, ins):
        body.append(" " + srclines[k])
    for s in inserted:
        body.append("+" + s)
    for k in range(ins, hi):
        body.append(" " + srclines[k])

    oldcount = hi - lo
    newcount = oldcount + len(inserted)
    head = "@@ -%d,%d +%d,%d @@" % (lo + 1, oldcount, lo + 1, newcount)
    return "\n".join([head] + body), None


def split_sections(text):
    """Split a git-format patch into (preamble, [(path, section_text)])."""
    lines = text.splitlines(keepends=True)
    pre, sections, cur, curpath = [], [], None, None
    for line in lines:
        if line.startswith("diff --git "):
            if cur is not None:
                sections.append((curpath, "".join(cur)))
            cur = [line]
            # diff --git a/X b/X
            parts = line.split()
            curpath = parts[2][2:] if len(parts) > 2 else None
        elif cur is None:
            pre.append(line)
        else:
            cur.append(line)
    if cur is not None:
        sections.append((curpath, "".join(cur)))
    return "".join(pre), sections


def rebuild_section(section, path, tree, want):
    """Replace a section's hunks with freshly generated ones."""
    src = os.path.join(tree, path)
    if not os.path.isfile(src):
        return None, "not in tree: %s" % src
    srclines = io.open(src, encoding="utf-8",
                       errors="replace").read().splitlines()

    hunks, problems = [], []
    for anchor, inserted, before in want:
        h, err = build_hunk(srclines, anchor, inserted, before)
        if err:
            problems.append("%s: %s" % (anchor[:40], err))
        else:
            # Keep the start line so the hunks can be ORDERED. A unified
            # diff must list them ascending: emitting a hunk at line 452
            # before one at line 218 made patch search forward from 452,
            # never find the second anchor, and report
            #     Hunk #2 FAILED at 216.
            # even though both anchors were present and unique.
            start = int(h.split("-", 1)[1].split(",", 1)[0])
            hunks.append((start, h))
    if problems:
        return None, "; ".join(problems)

    hunks.sort(key=lambda t: t[0])
    hunks = [h for _, h in hunks]

    # Keep the section's own header lines, drop its stale hunks.
    head = []
    for line in section.splitlines():
        if line.startswith("@@"):
            break
        head.append(line)
    # DROP the index line and put nothing back. The blob hashes no longer
    # describe anything. Do not substitute zeros for them: an all-zeros hash
    # on the old side is how git encodes a created path, so
    # "index 0000000..0000000" made patch announce
    #
    #     The next patch would create the file arch/arm/dts/Makefile,
    #     which already exists!  Assume -R? [n]
    #
    # and skip both sections while still exiting 0.  does not need
    # the line; it reads the --- and +++ paths.
    head = [l for l in head if not l.startswith("index ")]

    return ("\n".join(head) + "\n"
            + "\n".join(hunks) + "\n"), None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--patch", default=os.path.expanduser(
        "~/lmp/layers/meta-partner-arduino/recipes-bsp/u-boot/u-boot-fio/"
        "portenta-mx8mm/0001-Added-Portenta-X8-hw-support-need-to-test.patch"))
    ap.add_argument("--tree", default=os.path.expanduser(
        "~/lmp/build/tmp-lmp_base/work/portenta_x8-lmp-linux/u-boot-fio/"
        "imx-2023.04-r0/git"))
    ap.add_argument("--check", action="store_true",
                    help="report only, change nothing")
    args = ap.parse_args()

    if not os.path.isfile(args.patch):
        print("patch not found: %s" % args.patch, file=sys.stderr)
        return 2
    if not os.path.isdir(args.tree):
        print("tree not found: %s" % args.tree, file=sys.stderr)
        print("run the build far enough to unpack u-boot first",
              file=sys.stderr)
        return 2

    text = io.open(args.patch, encoding="utf-8", errors="replace").read()

    if MARKER in text:
        print("already regenerated (marker present)")
        return 0
    if args.check:
        print("would regenerate hunks for:")
        for p in sorted({f for f, _, _ in INSERTIONS}
                        | {f for f, _, _ in INSERTIONS_BEFORE}):
            print("  " + p)
        return 0

    # Group the wanted insertions per file, in file order.
    want = {}
    for f, a, ins in INSERTIONS:
        want.setdefault(f, []).append((a, ins, False))
    for f, a, ins in INSERTIONS_BEFORE:
        want.setdefault(f, []).append((a, ins, True))

    pre, sections = split_sections(text)
    out, touched, failed = [pre], [], []

    for path, sect in sections:
        if path in want:
            new, err = rebuild_section(sect, path, args.tree, want[path])
            if err:
                failed.append("%s: %s" % (path, err))
                out.append(sect)
            else:
                out.append(new)
                touched.append(path)
        else:
            out.append(sect)

    if failed:
        print("REFUSING to write - could not rebuild:", file=sys.stderr)
        for f in failed:
            print("  " + f, file=sys.stderr)
        return 1

    if not touched:
        print("no sections matched; patch unchanged", file=sys.stderr)
        return 1

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (args.patch, stamp)
    shutil.copyfile(args.patch, backup)

    body = "".join(out)
    # Record what was done, inside the patch's own commit message area.
    body = body.replace("\n---\n", "\n\n%s\n---\n" % MARKER, 1)
    if MARKER not in body:
        body = "# %s\n%s" % (MARKER, body)

    io.open(args.patch, "w", encoding="utf-8", newline="").write(body)

    print("regenerated hunks for:")
    for p in touched:
        print("  " + p)
    print("backup: %s" % backup)
    return 0


if __name__ == "__main__":
    sys.exit(main())
