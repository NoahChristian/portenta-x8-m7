#!/usr/bin/env python3
"""Give u-boot's SPL BSS limit a value, so configure cannot loop. No root.

SPDX-License-Identifier: MIT

    fix_uboot_spl_bss_size.py [--check]

THE FAILURE, WHICH LOOKED LIKE A MEMORY PROBLEM AND WAS NOT.

    ERROR: Task (...u-boot-fio_imx-2023.04.bb:do_configure) failed with
           exit code '137'

137 is 128 plus 9: the task was killed. The kernel log named it:

    Out of memory: Killed process 6973 (u-boot-fio:conf)
        total-vm:27226036kB, anon-rss:10870288kB

A Kconfig front end reaching 10.8 GB resident is not a build that needs more
memory. The configure log says what it was doing, for tens of thousands of
lines:

    Maximum size in memory allocated to the SPL BSS (SPL_BSS_MAX_SIZE) [] (NEW)

HOW A PROMPT BECOMES AN INFINITE LOOP. The recipe configures through
cml1.bbclass, whose whole body is:

    yes '' | oe_runmake oldconfig

`yes ''` answers every new symbol with an empty line, which means "take the
default". That works for a bool with a default of Y or N, and for a hex with
any default at all. CONFIG_SPL_BSS_MAX_SIZE has NO default on this part:

    config SPL_BSS_MAX_SIZE
        hex "Maximum size in memory allocated to the SPL BSS"
        depends on SPL_BSS_LIMIT
        default 0x100000 if ARCH_MX6 || RISCV
        default 0x80000 if ARCH_OMAP2PLUS || ARCH_SUNXI

ARCH_IMX8M is in neither list, and SPL_BSS_LIMIT is y, so the symbol is
required and empty. Kconfig rejects the empty answer and asks again; `yes`
supplies another empty line forever. Nothing times out, and the accumulated
output is what consumed the memory. Measured rather than inferred: bounded at
45 seconds, it asked 199,971 times.

ONE SYMBOL, AND THAT WAS CHECKED RATHER THAN HOPED. The same sequence was
reproduced on a throwaway tree and every prompt it emitted was collected:
SPL_SIZE_LIMIT, SPL_PAD_TO, SPL_MAX_SIZE, SPL_FRAMEWORK, DISPLAY_CPUINFO and
eight others all arrive WITH a default, so the empty line answers them. Only
SPL_BSS_MAX_SIZE prints an empty `[]`. Fixing this one ends the loop; there is
no second one waiting behind it.

THE VALUE IS NOT INVENTED. Both NXP reference boards in this same tree agree:

    configs/imx8mm_evk_defconfig:CONFIG_SPL_BSS_MAX_SIZE=0x2000
    configs/imx8mp_evk_defconfig:CONFIG_SPL_BSS_MAX_SIZE=0x2000

The first is the same part as this board. And a wrong value here fails LOUDLY
rather than quietly, which is why it is a safe thing to set: the symbol only
arms a linker assertion - "the linker checks that the actual memory used by
SPL from __bss_start to __bss_end does not exceed it" - so too small a number
breaks the build instead of shipping a bootloader that misbehaves.

WHY THE CONFIG FRAGMENT RATHER THAN THE DEFCONFIG. The recipe's configure
runs three steps in order: generate .config from the defconfig, merge the LmP
fragments over it, then oldconfig. The fragment is therefore read after the
defconfig and before the loop, so a value placed there is certain to be in
effect. It also needs no patch hunk arithmetic, and the file already carries
an `# SPL` section holding this board's other SPL settings, so the line goes
where a reader would look for it.

THIS IS A LOCAL EDIT TO A FETCHED LAYER. `repo sync` reverts it. Idempotent,
with a timestamped backup beside the original.
"""

import argparse
import io
import os
import shutil
import sys
import time

CFG = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/recipes-bsp/u-boot/u-boot-fio/"
    "portenta-mx8mm/lmp-base.cfg")

SYMBOL = "CONFIG_SPL_BSS_MAX_SIZE"
VALUE = "0x2000"
LINE = "%s=%s" % (SYMBOL, VALUE)

# The section this belongs in, as the file spells it.
SECTION = "# SPL"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    args = ap.parse_args()

    if not os.path.isfile(CFG):
        print("missing fragment: %s" % CFG, file=sys.stderr)
        return 2

    text = io.open(CFG, encoding="utf-8", errors="replace").read()
    lines = text.splitlines()

    existing = [i for i, l in enumerate(lines)
                if l.strip().startswith(SYMBOL)]
    if existing:
        for i in existing:
            if lines[i].strip() == LINE:
                print("already set: %s" % LINE)
                return 0
        print("%s is already present with a different value:" % SYMBOL,
              file=sys.stderr)
        for i in existing:
            print("  line %d: %s" % (i + 1, lines[i]), file=sys.stderr)
        print("refusing to overwrite someone else's deliberate value.",
              file=sys.stderr)
        return 1

    # Place it under the SPL heading if there is one, so the file stays
    # readable; otherwise append and say so.
    where = None
    for i, l in enumerate(lines):
        if l.strip() == SECTION:
            where = i + 1
            break

    if where is None:
        where = len(lines)
        note = "appended at the end - no %r heading found" % SECTION
    else:
        note = "inserted under the %r heading" % SECTION

    if args.check:
        print("fragment: %s" % CFG)
        print("would add: %s" % LINE)
        print("  %s, at line %d" % (note, where + 1))
        return 0

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (CFG, stamp)
    shutil.copyfile(CFG, backup)

    out = lines[:where] + [LINE] + lines[where:]
    io.open(CFG, "w", encoding="utf-8", newline="").write(
        "\n".join(out) + "\n")

    print("added %s" % LINE)
    print("  %s" % note)
    print("backup: %s" % backup)
    return 0


if __name__ == "__main__":
    sys.exit(main())
