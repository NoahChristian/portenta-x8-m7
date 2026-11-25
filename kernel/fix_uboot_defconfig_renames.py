#!/usr/bin/env python3
"""Rename two dead symbols in Arduino's u-boot defconfig. No root needed.

SPDX-License-Identifier: MIT

    fix_uboot_defconfig_renames.py [--check]

THE FAILURE MODE, AND WHY IT IS THE DANGEROUS ONE. Nothing fails. An unknown
symbol in a defconfig is not an error - Kconfig drops it and carries on, so
the build succeeds and produces a bootloader configured differently from the
one the vendor described. There is no message to grep for. The only way to
see it is to compare what the defconfig ASKED for against what reached
.config, which is what found this:

    17 of 189 symbols requested by portenta-x8_defconfig never arrived.

Two renames explain 15 of them. Both are dead names from before u-boot
2023.01, and this patch series was plainly written against an older u-boot -
the same staleness that broke two of its hunks outright.

RENAME 1, AND IT DECIDES WHETHER THE BOARD BOOTS.

    CONFIG_SYS_TEXT_BASE  ->  CONFIG_TEXT_BASE

`CONFIG_SYS_TEXT_BASE` no longer exists; `grep "^config SYS_TEXT_BASE"`
across every Kconfig in the tree finds nothing. So the link address was being
dropped and the live symbol left EMPTY:

    CONFIG_TEXT_BASE=
    CONFIG_HAVE_TEXT_BASE=y

That is the whole bootloader's link address, absent. The value is not in
doubt and is not being invented here: imx8mm_evk_defconfig, a board in this
same tree, carries `CONFIG_TEXT_BASE=0x40200000` - byte-identical to the
value Arduino sets under the dead name. Only the spelling changed.

RENAME 2, WHICH IS A GATE RATHER THAN A SETTING.

    CONFIG_DM_VIDEO  ->  CONFIG_VIDEO

`DM_VIDEO` is gone too; `config VIDEO` now carries its help text verbatim
("Enable driver model support for LCD/video"). Because every other display
symbol depends on the gate, one dead name silently took 14 others with it:
the two display drivers, the panel, the logo, the bitmap depths, the splash
screen and the bitmap command.

This one is a rename rather than a feature decision for the same reason as
the first: imx8mm_evk_defconfig enables the IDENTICAL driver set on the same
part in the same tree - the display serial interface bridge, the display
controller, the panel, the logo and the external encoder - and gates it with
`CONFIG_VIDEO=y`. The drivers therefore build in this tree with these
symbols. Leaving the gate dead would be choosing a headless bootloader by
accident, which is the one outcome that cannot be defended.

THE OTHER TWO DROPPED SYMBOLS ARE CORRECTLY INERT, checked individually
rather than waved through, because the cost of being wrong is a bootloader
that does not boot:

  - CONFIG_ENV_OFFSET `depends on ENV_IS_IN_EEPROM || ENV_IS_IN_MMC ||
    ENV_IS_IN_NAND || ENV_IS_IN_SPI_FLASH || ENV_IS_IN_SATA`. This board sets
    ENV_IS_IN_FAT, which is in none of those, so the symbol is unused here
    and its absence changes nothing.
  - CONFIG_CSF_SIZE `depends on IMX_HAB`, the high-assurance boot support,
    which this defconfig never enables. Also unused.

WHY THE PATCH IS EDITED AND NOT THE TREE. configs/portenta-x8_defconfig is
CREATED by patch 0001, so the tree's copy is rewritten on every do_patch.
Editing the patch is the only change that survives. Both edits rewrite the
text of lines the patch already adds, so no hunk line count moves and no
hunk header needs touching.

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
    "portenta-mx8mm/0001-Added-Portenta-X8-hw-support-need-to-test.patch")

# (dead name, live name, what it governs). Matched as a whole added line with
# its value, never as a bare substring: CONFIG_SYS_TEXT_BASE would otherwise
# also match inside a longer symbol name, and CONFIG_DM_VIDEO is a prefix of
# nothing today but costs nothing to anchor.
RENAMES = [
    ("CONFIG_SYS_TEXT_BASE", "CONFIG_TEXT_BASE", "bootloader link address"),
    ("CONFIG_DM_VIDEO", "CONFIG_VIDEO", "display gate"),
]


def rewrite(lines, dead, live):
    """Rename an added defconfig assignment. Returns (lines, hits)."""
    out = []
    hits = []
    for i, line in enumerate(lines):
        # Only an added line that assigns exactly this symbol.
        if line.startswith("+" + dead + "="):
            value = line.split("=", 1)[1]
            new = "+" + live + "=" + value
            hits.append((i, line, new))
            out.append(new)
        else:
            out.append(line)
    return out, hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    args = ap.parse_args()

    if not os.path.isfile(PATCH):
        print("missing patch: %s" % PATCH, file=sys.stderr)
        return 2

    original = io.open(PATCH, encoding="utf-8", errors="replace").read()
    lines = original.splitlines()

    all_hits = []
    for dead, live, what in RENAMES:
        lines, hits = rewrite(lines, dead, live)
        if not hits:
            # Already renamed, or never present. Distinguish them, because
            # "nothing to do" and "the thing I was looking for is not here"
            # are different answers and only one of them is fine.
            if any(l.startswith("+" + live + "=") for l in lines):
                print("already renamed: %s -> %s" % (dead, live))
            else:
                print("NOT FOUND and not already renamed: %s" % dead,
                      file=sys.stderr)
                print("  refusing to continue - the defconfig this script",
                      file=sys.stderr)
                print("  was written against has changed shape.",
                      file=sys.stderr)
                return 1
            continue
        if len(hits) != 1:
            print("%s is assigned %d times - need exactly 1"
                  % (dead, len(hits)), file=sys.stderr)
            return 1
        all_hits.append((dead, live, what, hits[0]))

    if not all_hits:
        print("nothing to do")
        return 0

    if args.check:
        print("patch: %s" % PATCH)
        for dead, live, what, (i, old, new) in all_hits:
            print()
            print("line %d  (%s)" % (i + 1, what))
            print("  -  %s" % old)
            print("  +  %s" % new)
        return 0

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (PATCH, stamp)
    shutil.copyfile(PATCH, backup)

    io.open(PATCH, "w", encoding="utf-8", newline="").write(
        "\n".join(lines) + "\n")

    for dead, live, what, (i, old, new) in all_hits:
        print("renamed %s -> %s  (%s)" % (dead, live, what))
    print("backup: %s" % backup)
    return 0


if __name__ == "__main__":
    sys.exit(main())
