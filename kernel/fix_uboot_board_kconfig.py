#!/usr/bin/env python3
"""Drop a stale `source` line from Arduino's u-boot patch 0001. No root needed.

SPDX-License-Identifier: MIT

    fix_uboot_board_kconfig.py [--check]

THE FAILURE. do_patch succeeded and do_configure failed immediately after:

    scripts/kconfig/conf  --defconfig=arch/../configs/portenta-x8_defconfig
    board/arduino/portenta-x8/Kconfig:12: can't open file
        "board/freescale/common/Kconfig"
    make[2]: *** [portenta-x8_defconfig] Error 1
    ERROR: oe_runmake failed

WHY THIS IS A DIFFERENT PROBLEM FROM THE PATCH WORK ALREADY DONE. The other
two fixes in this directory repaired hunks whose CONTEXT had drifted, so the
patch would not apply. This hunk applies perfectly - it creates a new file,
and a new file has no context to drift. What is stale is the CONTENT it
writes: a path that no longer exists in the tree it writes into. A patch can
be entirely applicable and still produce a tree that does not configure, so
"all patches apply" was never the same claim as "the recipe builds".

WHAT HAPPENED UPSTREAM. The file was renamed, not deleted:

    d622b089230 nxp: Rename board/freescale/common/Kconfig to arch/Kconfig.nxp

WHY THE LINE IS DELETED RATHER THAN REPOINTED AT THE NEW NAME. Because the
renamed file is already pulled in for every board, from arch/Kconfig line 488:

    source "arch/Kconfig.nxp"

A board that sourced it again would be asking for the same 52 symbols twice.
No other board in the tree sources it; board/engicam/imx8mm/Kconfig is
identical to this one through its first eleven lines and simply stops. So
deleting the line restores the convention the rest of the tree follows,
rather than inventing a third arrangement.

WHAT IS LOST BY DELETING IT: nothing that this board sets. Checked rather
than assumed, because a config symbol that silently stops being defined is
dropped from the defconfig without an error - the build would succeed and
produce a different bootloader, which is the expensive way to find out.

  - The symbols in arch/Kconfig.nxp are Layerscape and PowerPC secure-boot
    machinery. portenta-x8_defconfig sets none of them.
  - CONFIG_CSF_SIZE, which the defconfig DOES set, was never in that file
    anyway. It is defined in arch/arm/mach-imx/Kconfig, gated on IMX_HAB -
    which this defconfig never enables - so it is dropped from the generated
    configuration whether this line is here or not.

HOW THAT WAS ESTABLISHED, because reasoning about Kconfig is unreliable. Both
arrangements were generated and compared: the line deleted, and the line
repointed at arch/Kconfig.nxp. The two configurations differ only in WHERE
the shared-NXP section is emitted; not one setting differs between them. So
deleting loses exactly nothing that repointing would have added, and that is
a measured result rather than an argument.

An earlier version of this file claimed CONFIG_CSF_SIZE survives. It does
not, and the check that appeared to confirm it had tested nothing - a shell
loop whose variable never expanded, so it compared 189 symbols against an
empty pattern and reported every one of them present. The symbol's own
`depends on` line is what settles it.

ABOUT THE `index` LINE. It is left exactly as the vendor wrote it, so it now
names a blob hash that does not match the content being written. `patch`
creates this file from the /dev/null source line and never reads the hash, so
this is inert here - but `git apply` would reject it. Changing a hash to one
computed by hand is how an earlier fix in this directory broke: an invented
index value made `patch` quietly skip two sections and still exit 0. Leaving
the vendor's value alone is the smaller risk.

THIS IS A LOCAL PATCH TO A FETCHED LAYER. `repo sync` reverts it. Idempotent,
with a timestamped backup beside the original.
"""

import argparse
import io
import os
import re
import shutil
import sys
import time

PATCH = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/recipes-bsp/u-boot/u-boot-fio/"
    "portenta-mx8mm/0001-Added-Portenta-X8-hw-support-need-to-test.patch")

TARGET = "board/arduino/portenta-x8/Kconfig"
STALE = '+source "board/freescale/common/Kconfig"'

# A new-file hunk, whose old side is empty.
HUNK_RE = re.compile(r"^@@ -0,0 \+1,(\d+) @@")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    args = ap.parse_args()

    if not os.path.isfile(PATCH):
        print("missing patch: %s" % PATCH, file=sys.stderr)
        return 2

    text = io.open(PATCH, encoding="utf-8", errors="replace").read()
    lines = text.splitlines()

    hits = [i for i, l in enumerate(lines) if l == STALE]
    if not hits:
        if "board/freescale/common/Kconfig" in text:
            print("the path is still mentioned but not as the expected added",
                  file=sys.stderr)
            print("line - refusing to guess:", file=sys.stderr)
            for i, l in enumerate(lines):
                if "board/freescale/common/Kconfig" in l:
                    print("  line %d: %r" % (i + 1, l), file=sys.stderr)
            return 1
        print("already fixed - the stale source line is gone")
        return 0
    if len(hits) != 1:
        print("the stale line appears %d times - need exactly 1" % len(hits),
              file=sys.stderr)
        return 1
    at = hits[0]

    # Walk back to this hunk's header, and prove it belongs to the file the
    # error names. Editing the right-looking hunk of the wrong file would
    # produce a patch that still applies and still fails to configure.
    start = at
    while start >= 0 and not lines[start].startswith("@@"):
        start -= 1
    if start < 0:
        print("no @@ header above the stale line", file=sys.stderr)
        return 1

    owner = None
    for j in range(start, -1, -1):
        if lines[j].startswith("+++ "):
            owner = lines[j][4:].strip()
            break
    if owner not in ("b/" + TARGET, TARGET):
        print("the stale line sits in %r, expected %r"
              % (owner, "b/" + TARGET), file=sys.stderr)
        return 1

    m = HUNK_RE.match(lines[start])
    if not m:
        print("hunk header is %r, expected a new-file header"
              % lines[start], file=sys.stderr)
        return 1
    count = int(m.group(1))

    # Take the stale line and ONE adjacent blank, leaving a single blank
    # before `endif` - the shape every other board's file has.
    drop = [at]
    if at + 1 < len(lines) and lines[at + 1] == "+":
        drop.append(at + 1)
    elif at - 1 >= 0 and lines[at - 1] == "+":
        drop.append(at - 1)

    new_count = count - len(drop)
    new_header = "@@ -0,0 +1,%d @@" % new_count

    if args.check:
        print("patch:  %s" % PATCH)
        print("hunk:   %s  ->  %s" % (lines[start], new_header))
        print("dropping %d line(s):" % len(drop))
        for i in sorted(drop):
            print("  %d: %s" % (i + 1, lines[i]))
        print()
        print("resulting file body:")
        for i in range(start + 1, start + 1 + count):
            if i in drop:
                continue
            print("    " + lines[i][1:])
        return 0

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (PATCH, stamp)
    shutil.copyfile(PATCH, backup)

    out = []
    for i, l in enumerate(lines):
        if i in drop:
            continue
        out.append(new_header if i == start else l)
    io.open(PATCH, "w", encoding="utf-8", newline="").write(
        "\n".join(out) + "\n")

    print("dropped the stale source line from %s" % TARGET)
    print("  hunk count %d -> %d" % (count, new_count))
    print("backup: %s" % backup)
    return 0


if __name__ == "__main__":
    sys.exit(main())
