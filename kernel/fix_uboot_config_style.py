#!/usr/bin/env python3
"""Convert the machine from UBOOT_MACHINE to UBOOT_CONFIG so imx-boot runs.

SPDX-License-Identifier: MIT

    fix_uboot_config_style.py [--check] [--revert] [--type emmc]

THE FAILURE. The bootloader image is never assembled, and nothing says so:

    NOTE: recipe imx-boot-1.0-r0: task do_compile: Succeeded

Its log is two lines with no `make` between them. Both imx-boot's compile and
deploy bodies are wrapped in

    for type in ${UBOOT_CONFIG}; do ... done

and this machine never sets UBOOT_CONFIG, so the loop runs zero times. The
task then reports success having built nothing, and do_deploy fails on the
first thing it installs unconditionally:

    install: cannot stat '.../git/iMX8M/mkimage_imx8': No such file or directory

The emptiness is consistent rather than loud, which is why it survived: every
stage interpolates ${UBOOT_CONFIG} into its filenames and they all agree on
nothing, so u-boot deploys happily and LmP's copy_uboot_spl finds its inputs:

    u-boot-portenta-x8.bin-
    u-boot-spl.bin-portenta-x8-
    imx-boot-tools/u-boot-spl-nodtb.bin-portenta-x8-

WHY THIS IS NOT FIXED IN local.conf OR IN A CLASS. Both were tried.
uboot-config.bbclass refuses the two styles together:

    if ubootmachine and ubootconfig:
        raise bb.parse.SkipRecipe("You cannot use UBOOT_MACHINE and
                                   UBOOT_CONFIG at the same time.")

so UBOOT_MACHINE has to be empty first. It cannot be emptied from outside the
machine configuration:

  - A plain `UBOOT_MACHINE = ""` loses to the machine's
    `UBOOT_MACHINE:portenta-x8 = ...`, because bitbake resolves by override
    specificity rather than by which file was read last. Measured: imx-boot
    was still skipped with exactly that message.
  - An override of the same specificity, or `:forcevariable`, WOULD win and
    would then break u-boot instead. uboot-config.bbclass rebuilds the
    variable with `d.appendVar('UBOOT_MACHINE', ...)`, which appends to the
    base name; any override assignment masks that result at expansion, so
    UBOOT_MACHINE would expand empty, u-boot's own
    `for config in ${UBOOT_MACHINE}` would run zero times, and the SAME
    class of silent no-op would move from the bootloader image to the
    bootloader itself.

So the two styles are alternatives by design and the choice belongs where the
machine makes it. This edits that line.

WHAT CHANGES, AND WHAT DOES NOT. Every filename that carries ${UBOOT_CONFIG}
gains the type name in place of nothing, consistently on both sides - u-boot
deploys `u-boot-portenta-x8.bin-emmc` and imx-boot looks for exactly that.
The config itself is unchanged: the flag's first field is the same
`portenta-x8_config` the machine named, and uboot-config.bbclass puts it back
into UBOOT_MACHINE. The generic names other recipes use - `imx-boot`,
`u-boot.itb`, `Image`, `uEnv.txt` - are symlinks and are unaffected, which is
what IMAGE_BOOT_FILES refers to.

WHY THE TYPE IS CALLED "emmc". The field is a label that ends up in
filenames, and this board boots from eMMC. "fspi" and "nand" are avoided
deliberately: both imx-boot and this machine branch on those exact words to
pick a different build target, so reusing one would quietly change what gets
built.

    IMXBOOT_TARGETS = "${@bb.utils.contains('UBOOT_CONFIG', 'fspi',
        'flash_evk_flexspi', 'flash_evk', d)}"

THE SECOND FIELD IS LEFT EMPTY ON PURPOSE. `UBOOT_CONFIG[type]` is
"config,images,binary" and the second field is APPENDED TO IMAGE_FSTYPES by
uboot-config.bbclass. Writing anything there would add an image type to the
build as a side effect of naming a bootloader config.

THIS IS A LOCAL EDIT TO A FETCHED LAYER. `repo sync` reverts it. Idempotent,
with a timestamped backup beside the original, and --revert to undo.
"""

import argparse
import io
import os
import shutil
import sys
import time

CONF = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/conf/machine/portenta-x8.conf")

OLD = 'UBOOT_MACHINE:portenta-x8 = "portenta-x8_config"'

MARK = "# changed by kernel/fix_uboot_config_style.py:"


def new_lines(uboot_type):
    return [
        MARK,
        "#   UBOOT_MACHINE:portenta-x8 = \"portenta-x8_config\"",
        "# imx-boot's compile and deploy loop over UBOOT_CONFIG, so with only",
        "# UBOOT_MACHINE set they run zero times and no bootloader image is",
        "# ever assembled. The two styles cannot both be set.",
        'UBOOT_CONFIG:portenta-x8 = "%s"' % uboot_type,
        '# Second field is left empty: it would be appended to IMAGE_FSTYPES.',
        'UBOOT_CONFIG[%s] = "portenta-x8_config"' % uboot_type,
    ]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--type", default="emmc",
                    help="the UBOOT_CONFIG type name (default: emmc)")
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    ap.add_argument("--revert", action="store_true",
                    help="put the original UBOOT_MACHINE line back")
    args = ap.parse_args()

    if args.type in ("fspi", "nand"):
        print("refusing type %r: imx-boot and this machine both branch on"
              % args.type, file=sys.stderr)
        print("that word to choose a different build target.",
              file=sys.stderr)
        return 1

    if not os.path.isfile(CONF):
        print("missing machine config: %s" % CONF, file=sys.stderr)
        return 2

    text = io.open(CONF, encoding="utf-8", errors="replace").read()
    lines = text.splitlines()

    applied = MARK in lines

    if args.revert:
        if not applied:
            print("not applied - nothing to revert")
            return 0
        i = lines.index(MARK)
        j = i
        while j < len(lines) and not lines[j].startswith("UBOOT_CONFIG["):
            j += 1
        if j >= len(lines):
            print("the marked block looks truncated - revert by hand",
                  file=sys.stderr)
            return 1
        if args.check:
            print("would restore: %s" % OLD)
            return 0
        stamp = time.strftime("%Y%m%d-%H%M%S")
        shutil.copyfile(CONF, "%s.bak-%s" % (CONF, stamp))
        out = lines[:i] + [OLD] + lines[j + 1:]
        io.open(CONF, "w", encoding="utf-8", newline="").write(
            "\n".join(out) + "\n")
        print("reverted to %s" % OLD)
        return 0

    if applied:
        print("already applied")
        return 0

    hits = [i for i, l in enumerate(lines) if l.strip() == OLD]
    if len(hits) != 1:
        print("found %d lines matching %r - need exactly 1"
              % (len(hits), OLD), file=sys.stderr)
        return 1
    at = hits[0]

    repl = new_lines(args.type)

    if args.check:
        print("file: %s" % CONF)
        print("line %d" % (at + 1))
        print("  -  %s" % lines[at])
        for l in repl:
            print("  +  %s" % l)
        return 0

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (CONF, stamp)
    shutil.copyfile(CONF, backup)

    out = lines[:at] + repl + lines[at + 1:]
    io.open(CONF, "w", encoding="utf-8", newline="").write(
        "\n".join(out) + "\n")

    print("converted the machine to the UBOOT_CONFIG style, type %r"
          % args.type)
    print("backup: %s" % backup)
    print()
    print("Confirm bitbake agrees, rather than trusting this - the failure")
    print("this fixes was itself a task that reported success:")
    print("    bitbake -e imx-boot | grep -E '^(UBOOT_CONFIG|UBOOT_MACHINE)='")
    return 0


if __name__ == "__main__":
    sys.exit(main())
