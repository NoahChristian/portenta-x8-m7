#!/usr/bin/env python3
"""Point Arduino's M7 firmware recipe at the toolchain it already depends on.

SPDX-License-Identifier: MIT

    fix_m7_firmware_toolchain.py [--check]

THE FAILURE.

    NOTE: Building stm32h7 firmware with cortex-m7 arch
      CC        build/src/system_stm32h7xx_dualcore_boot_cm4_cm7.o
    /bin/bash: line 1: arm-none-eabi-gcc: command not found
    make: *** [Makefile:228: ...] Error 127

WHAT THIS RECIPE IS, AND WHY IT CANNOT SIMPLY BE SKIPPED. It builds the M7
bridge firmware from a pinned revision and installs, beside the binary, the
scripts this project's recovery path is built on: program.sh, program-h7.sh,
reset.sh and openocd_script-imx_gpio.cfg - the bit-banged debug path from
Linux into the STM32. Dropping the recipe would drop the way back.

THE RECIPE ALREADY DECLARES THE DEPENDENCY. It is not missing:

    DEPENDS += " gcc-arm-none-eabi-native "

And the compiler really is staged into the recipe's own native sysroot. It is
simply not anywhere that PATH reaches:

    recipe-sysroot-native/usr/share/gcc-arm-none-eabi/bin/arm-none-eabi-gcc

Yocto puts recipe-sysroot-native/usr/bin on PATH. The toolchain recipe is
three lines - `inherit native` over an include whose do_install copies the
unpacked vendor tarball into ${datadir}/gcc-arm-none-eabi - and nothing stages
anything into bindir. That is deliberate on the toolchain's side: a consumer
is expected to point at it. The only other consumer of it in the layer that
provides it does exactly that:

    EXTRA_OEMAKE += "CROSS_COMPILE=${RECIPE_SYSROOT_NATIVE}${datadir}/\\
                     gcc-arm-none-eabi/bin/arm-none-eabi-"

SO THE RECIPE AS WRITTEN ONLY EVER BUILT ON A HOST THAT HAPPENED TO HAVE THE
BARE-METAL TOOLCHAIN INSTALLED SYSTEM-WIDE. Host contamination, which Yocto
exists to prevent, and which is invisible on the machine that has the tool.
Installing arm-none-eabi-gcc into the build environment would make this build
work and would leave the recipe just as dependent on the environment as it
is now, so the sysroot path is used instead.

WHY `CROSS_COMPILE` ON THE MAKE LINE RATHER THAN A PATH PREPEND, and why not
EXTRA_OEMAKE. Three reasons, in order of how much they matter:

  - EXTRA_OEMAKE WOULD DO NOTHING HERE. The recipe calls plain `make`, not
    `oe_runmake`, so that variable is never consulted. Adding it and seeing
    the same failure is the trap this note exists to prevent.
  - The Makefile derives every tool from one variable - CC, CXX, AS and
    OBJCOPY are all `$(CROSS_COMPILE)something`, and the string
    `arm-none-eabi` appears nowhere else in it - so one override covers all
    of them. A make command-line assignment beats the Makefile's own
    `CROSS_COMPILE = arm-none-eabi-`, which is a plain assignment.
  - The plain `make` is kept. The recipe deliberately unsets LDFLAGS, CFLAGS,
    CPPFLAGS and CFLAGS_ASM first, which says it wants a clean environment
    for a bare-metal build; switching to oe_runmake would hand those flags
    back to it and change what is being compiled, for no reason connected to
    this failure.

THIS IS A LOCAL EDIT TO A FETCHED LAYER. `repo sync` reverts it. Idempotent,
with a timestamped backup beside the original.
"""

import argparse
import io
import os
import shutil
import sys
import time

RECIPE = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/recipes-kernel/linux-firmware/"
    "linux-firmware-arduino-portenta-x8-stm32h7_git.bb")

# The bare call, exactly as the recipe writes it, inside do_compile.
OLD = "    make"

# Bitbake expands both of these before the shell sees the line.
PREFIX = ("${RECIPE_SYSROOT_NATIVE}${datadir}/gcc-arm-none-eabi/bin/"
          "arm-none-eabi-")
NEW = '    make CROSS_COMPILE="%s"' % PREFIX

MARKER = "CROSS_COMPILE="


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    args = ap.parse_args()

    if not os.path.isfile(RECIPE):
        print("missing recipe: %s" % RECIPE, file=sys.stderr)
        return 2

    text = io.open(RECIPE, encoding="utf-8", errors="replace").read()
    lines = text.splitlines()

    if any(MARKER in l for l in lines):
        print("already fixed - the recipe passes CROSS_COMPILE")
        return 0

    # The bare `make` must be unambiguous. do_install has none today, but a
    # second one appearing later would make this edit a coin toss, and the
    # wrong one would leave a recipe that still fails the same way.
    hits = [i for i, l in enumerate(lines) if l == OLD]
    if len(hits) != 1:
        print("found %d lines exactly equal to %r - need exactly 1"
              % (len(hits), OLD), file=sys.stderr)
        for i in hits:
            print("  line %d" % (i + 1), file=sys.stderr)
        return 1
    at = hits[0]

    # And it must be the one inside do_compile.
    owner = None
    for j in range(at, -1, -1):
        if lines[j].startswith("do_") and lines[j].rstrip().endswith("() {"):
            owner = lines[j].split("(")[0]
            break
    if owner != "do_compile":
        print("the bare make sits in %r, expected do_compile" % owner,
              file=sys.stderr)
        return 1

    if args.check:
        print("recipe: %s" % RECIPE)
        print("line %d, inside %s()" % (at + 1, owner))
        print("  -  %s" % lines[at])
        print("  +  %s" % NEW)
        return 0

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (RECIPE, stamp)
    shutil.copyfile(RECIPE, backup)

    lines[at] = NEW
    io.open(RECIPE, "w", encoding="utf-8", newline="").write(
        "\n".join(lines) + "\n")

    print("pointed do_compile at the staged bare-metal toolchain")
    print("  line %d" % (at + 1))
    print("backup: %s" % backup)
    return 0


if __name__ == "__main__":
    sys.exit(main())
