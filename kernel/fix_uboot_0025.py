#!/usr/bin/env python3
"""Port one stale hunk of Arduino's u-boot patch 0025. No root needed.

SPDX-License-Identifier: MIT

    fix_uboot_0025.py [--check]

THE FAILURE.

    patching file common/spl/spl_mmc.c
    Hunk #1 FAILED at 303.
    Hunk #2 succeeded at 462 with fuzz 2 (offset 37 lines).
    1 out of 2 hunks FAILED -- rejects in file common/spl/spl_mmc.c
    Patch 0025-Enables-boot-from-both-emmc-and-sdcard.patch does not apply

WHAT THE PATCH WANTS. SPL should take the FAT partition at run time instead of
from a compile-time constant, so one image boots from either eMMC or SD card:

        err = spl_load_image_fat(spl_image, bootdev, mmc_get_blk_desc(mmc),
    -                            CONFIG_SYS_MMCSD_FS_BOOT_PARTITION,
    +                            spl_boot_device(),
                                 filename);

WHY IT FAILS. u-boot 2023.04 refactored the same code for the same reason.
The constant is no longer written at the call site; a local variable is:

    __maybe_unused int partition = CONFIG_SYS_MMCSD_FS_BOOT_PARTITION;
    #if CONFIG_SYS_MMCSD_FS_BOOT_PARTITION == -1
            ... scan for the first bootable MBR partition ...
            partition = type_part;
    #endif
            err = spl_load_image_fat(spl_image, bootdev, mmc_get_blk_desc(mmc),
                                     partition,
                                     filename);

So the line the patch wants to REMOVE no longer exists. The hunk is stale in
its removal line, not merely in its surrounding context, which is why no
amount of fuzz finds it.

WHY PORT IT RATHER THAN ADOPT UPSTREAM'S MECHANISM. Setting
`CONFIG_SYS_MMCSD_FS_BOOT_PARTITION=-1` would turn on upstream's own
auto-detection and arguably supersede the patch. That is a different boot
behavior from the one the rest of this board's support was written against,
and it is a BOOTLOADER change on a board whose only recovery path is a full
eMMC restore - there is a single OSTree deployment and so no rollback slot.
Keeping the vendor's semantics is the change that can be reasoned about from
what already works. Upstream's mechanism is recorded here as the alternative,
not taken.

WHY ONLY ONE HUNK IS REWRITTEN. 0025 carries five hunks across four files and
four apply cleanly. Regenerating the whole file section would discard hunk 2,
which works. This rewrites exactly the hunk that fails.

THIS IS A LOCAL PATCH TO A FETCHED LAYER. `repo sync` reverts it. Idempotent,
with a timestamped backup beside the original.
"""

import argparse
import io
import os
import shutil
import sys
import time

PATCH = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/recipes-bsp/u-boot/u-boot-fio/"
    "portenta-mx8mm/0025-Enables-boot-from-both-emmc-and-sdcard.patch")
TREE = os.path.expanduser(
    "~/lmp/build/tmp-lmp_base/work/portenta_x8-lmp-linux/u-boot-fio/"
    "imx-2023.04-r0/git")
TARGET = "common/spl/spl_mmc.c"

TAB4 = "\t\t\t\t "

# The line the patch removes, as written, and as the tree now spells the
# same argument.
OLD_REMOVAL = TAB4 + "CONFIG_SYS_MMCSD_FS_BOOT_PARTITION,"
NEW_REMOVAL = TAB4 + "partition,"
ADDITION = TAB4 + "spl_boot_device(),"

# NEW_REMOVAL is NOT unique. The same argument is passed at two call sites,
# one for FAT and one for ext:
#
#   329  err = spl_load_image_fat(spl_image, bootdev, mmc_get_blk_desc(mmc),
#   330                           partition,
#   344  err = spl_load_image_ext(spl_image, bootdev, mmc_get_blk_desc(mmc),
#   345                           partition,
#
# The patch's hunk header names spl_mmc_do_fs_boot and its context names the
# FAT call, so only that site is wanted - the vendor left the ext path alone.
# Anchoring on the CALL line, which is unique, selects the right one.
# Anchoring on the argument alone would have been a coin toss between the
# boot path that was intended and one that was not.
CALL_ANCHOR = ("\terr = spl_load_image_fat(spl_image, bootdev, "
               "mmc_get_blk_desc(mmc),")

CONTEXT = 3


def find_unique(lines, needle):
    hits = [i for i, l in enumerate(lines) if l == needle]
    return (hits[0] if len(hits) == 1 else None), len(hits)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report the replacement, change nothing")
    args = ap.parse_args()

    src = os.path.join(TREE, TARGET)
    for p, what in ((PATCH, "patch"), (src, "source file")):
        if not os.path.isfile(p):
            print("missing %s: %s" % (what, p), file=sys.stderr)
            return 2

    srclines = io.open(src, encoding="utf-8",
                       errors="replace").read().splitlines()

    call, n = find_unique(srclines, CALL_ANCHOR)
    if call is None:
        print("call anchor appears %d times in %s - need exactly 1"
              % (n, TARGET), file=sys.stderr)
        return 1

    # The argument sits on the line after the call.
    at = call + 1
    if at >= len(srclines) or srclines[at] != NEW_REMOVAL:
        got = srclines[at] if at < len(srclines) else None
        print("line after the call is %r, expected %r" % (got, NEW_REMOVAL),
              file=sys.stderr)
        return 1

    lo = max(0, at - CONTEXT)
    hi = min(len(srclines), at + 1 + CONTEXT)

    body = []
    for k in range(lo, at):
        body.append(" " + srclines[k])
    body.append("-" + srclines[at])
    body.append("+" + ADDITION)
    for k in range(at + 1, hi):
        body.append(" " + srclines[k])

    count = hi - lo  # one line out, one line in, so both sides match
    new_hunk = "\n".join(
        ["@@ -%d,%d +%d,%d @@" % (lo + 1, count, lo + 1, count)] + body)

    text = io.open(PATCH, encoding="utf-8", errors="replace").read()

    if ADDITION in text and "CONFIG_SYS_MMCSD_FS_BOOT_PARTITION" not in text:
        print("already ported")
        return 0

    lines = text.splitlines()

    # Find the stale hunk by its removal line.
    idx = None
    for i, l in enumerate(lines):
        if l.startswith("-") and "CONFIG_SYS_MMCSD_FS_BOOT_PARTITION" in l:
            idx = i
            break
    if idx is None:
        print("could not find the stale removal line in the patch",
              file=sys.stderr)
        return 1

    start = idx
    while start >= 0 and not lines[start].startswith("@@"):
        start -= 1
    if start < 0:
        print("no @@ header above the stale line", file=sys.stderr)
        return 1

    end = idx
    while end + 1 < len(lines) and not lines[end + 1].startswith(
            ("@@", "diff --git ", "--- ", "+++ ")):
        end += 1

    if args.check:
        print("would replace patch lines %d-%d with:" % (start + 1, end + 1))
        for l in new_hunk.splitlines():
            print("    " + l)
        return 0

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (PATCH, stamp)
    shutil.copyfile(PATCH, backup)

    out = lines[:start] + new_hunk.splitlines() + lines[end + 1:]
    io.open(PATCH, "w", encoding="utf-8", newline="").write(
        "\n".join(out) + "\n")

    print("ported hunk 1 of 0025 for %s" % TARGET)
    print("  anchored on the FAT call at source line %d" % (call + 1))
    print("  hunk now starts at line %d" % (lo + 1))
    print("backup: %s" % backup)
    return 0


if __name__ == "__main__":
    sys.exit(main())
