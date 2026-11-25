#!/usr/bin/env python3
"""Pin u-boot to the version Arduino's patch series was written for.

SPDX-License-Identifier: MIT

    pin_uboot_version.py [--version imx-2022.04] [--check]

WHY. LmP offers two u-boot recipes for this part and selects the newer one:

    layers/meta-lmp/meta-lmp-base/recipes-bsp/u-boot/u-boot-fio_imx-2022.04.bb
    layers/meta-lmp/meta-lmp-base/recipes-bsp/u-boot/u-boot-fio_imx-2023.04.bb

    lmp-machine-custom.inc:356
        PREFERRED_VERSION_u-boot-fio:mx8mm-nxp-bsp ?= "imx-2023.04"

Arduino's patch series was written against the OLDER one, and building it
against the newer one produced six separate failures, each a rename or a
migration that landed in u-boot between 2022.04 and 2023.04:

    1. two patch hunks whose context had drifted        (0001)
    2. a hunk whose removal line no longer existed      (0025)
    3. a Kconfig path renamed to arch/Kconfig.nxp
    4. CONFIG_SYS_TEXT_BASE renamed to CONFIG_TEXT_BASE, so the whole
       bootloader's link address was silently dropped
    5. CONFIG_SPL_BSS_MAX_SIZE newly required and without a default on this
       part, which turned `yes '' | make oldconfig` into an infinite loop
       that reached 10.8 GB before the kernel killed it
    6. seventeen board-header symbols renamed CONFIG_* to CFG_*, the first
       of which breaks the instruction that gives u-boot its stack

Fixes 1 to 5 were written and verified before 6 was found. Fixing symbols one
build at a time was the wrong shape of work: the failures were not
independent, they were one root cause - the series and the tree are a
generation apart - and 6 was evidence that the list had no visible end.

WHAT THE MEASUREMENT SHOWED. The PRISTINE series, with every local fix
reverted, applied to imx-2022.04 through the recipe's own do_patch:

                            imx-2023.04          imx-2022.04
    failed hunks            2 patches             0
    rejects                 yes                   0
    fuzzed hunks            2                     1
    do_patch                failed                Succeeded
    do_configure            failed twice          Succeeded
    do_compile              failed                Succeeded

And the symbols that were broken are simply correct there, because the
vendor's spellings are the live ones:

    CONFIG_SYS_TEXT_BASE=0x40200000     with CONFIG_HAVE_SYS_TEXT_BASE=y
    CONFIG_DM_VIDEO=y                   and the whole display stack with it

That last one matters beyond the build. On the newer u-boot the display gate
was a dead name and then explicitly disabled by an LmP fragment, so the
bootloader came out headless - not by anyone's decision. Here the panel, the
display serial interface bridge, the display controller and the external
encoder are all enabled, which is what the vendor's defconfig asks for.

WHY THE MACHINE OVERRIDE IS REPEATED HERE. The layer sets this under
`:mx8mm-nxp-bsp`. A plain `PREFERRED_VERSION_u-boot-fio` in local.conf loses
to it, because bitbake resolves by override specificity and not by which file
was read last - so the pin would appear to be set and have no effect. The
override is repeated, with a hard assignment to beat the layer's `?=`.

WHAT IS GIVEN UP. The newer u-boot's fixes and its newer NXP support. Nothing
in this project needs either, and the older one is what the board's own
vendor targeted. If a future bump to 2023.04 is wanted, the six fixes are
recorded in this directory and in kernel/README.md - they are not applied,
and applying them is the START of that work rather than the end of it.
"""

import argparse
import io
import os
import sys

LOCAL_CONF = os.path.expanduser("~/lmp/build/conf/local.conf")

MARK = "# --- u-boot version pin (see kernel/pin_uboot_version.py) ---"
END = "# --- end u-boot version pin ---"

# The machine override the layer uses, which this must match to win.
OVERRIDE = "mx8mm-nxp-bsp"

# The ad-hoc block an earlier experiment left behind, replaced by this one.
OLD_MARKS = [
    "# --- B test: does the vendor patch series target u-boot imx-2022.04? ---",
    "# --- end B test ---",
]


def block(version):
    return [
        MARK,
        "# Arduino's patch series targets this u-boot. The newer recipe LmP",
        "# would otherwise select needs six local fixes and was abandoned;",
        "# the reasoning is in kernel/README.md.",
        "#",
        "# The override is repeated from the layer because bitbake resolves",
        "# by override specificity, not by file order: a plain",
        "# PREFERRED_VERSION_u-boot-fio here would silently lose.",
        'PREFERRED_VERSION_u-boot-fio:%s = "%s"' % (OVERRIDE, version),
        END,
    ]


def strip_block(lines, start_mark, end_mark):
    """Remove one marked block. Returns (lines, found)."""
    try:
        i = lines.index(start_mark)
    except ValueError:
        return lines, False
    j = i
    while j < len(lines) and lines[j] != end_mark:
        j += 1
    if j >= len(lines):
        return lines, False
    # Also take a single blank line directly above, so repeated runs do not
    # accumulate blank lines.
    if i > 0 and lines[i - 1] == "":
        i -= 1
    return lines[:i] + lines[j + 1:], True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", default="imx-2022.04",
                    help="recipe version to pin (default: imx-2022.04)")
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    args = ap.parse_args()

    if not os.path.isfile(LOCAL_CONF):
        print("missing %s" % LOCAL_CONF, file=sys.stderr)
        return 2

    text = io.open(LOCAL_CONF, encoding="utf-8", errors="replace").read()
    lines = text.splitlines()

    # A pin written by hand, outside any block, would be invisible to this
    # script and would fight it. Refuse rather than add a second one.
    stray = [i for i, l in enumerate(lines)
             if l.strip().startswith("PREFERRED_VERSION_u-boot-fio")
             and MARK not in lines[max(0, i - 9):i]
             and OLD_MARKS[0] not in lines[max(0, i - 9):i]]
    if stray:
        print("local.conf already sets this outside a managed block:",
              file=sys.stderr)
        for i in stray:
            print("  line %d: %s" % (i + 1, lines[i]), file=sys.stderr)
        print("remove it by hand, then re-run.", file=sys.stderr)
        return 1

    lines, had_old = strip_block(lines, OLD_MARKS[0], OLD_MARKS[1])
    lines, had_mine = strip_block(lines, MARK, END)

    new = lines + [""] + block(args.version)

    if args.check:
        print("file: %s" % LOCAL_CONF)
        if had_old:
            print("would replace the earlier ad-hoc test block")
        if had_mine:
            print("would replace the existing pin block")
        print("would write:")
        for l in block(args.version):
            print("    " + l)
        return 0

    io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
        "\n".join(new) + "\n")

    if had_old:
        print("replaced the earlier ad-hoc test block")
    print('pinned u-boot-fio to "%s" for %s' % (args.version, OVERRIDE))
    print()
    print("Confirm what bitbake really selected, rather than trusting this:")
    print("    bitbake -e u-boot-fio | grep -E '^(PV|SRCBRANCH)='")
    return 0


if __name__ == "__main__":
    sys.exit(main())
