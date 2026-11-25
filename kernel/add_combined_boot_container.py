#!/usr/bin/env python3
"""Also build the combined boot container, which is what uuu can flash.

SPDX-License-Identifier: MIT

    add_combined_boot_container.py [--check] [--revert]

WHY. The board's own boot scheme splits the bootloader in two: an SPL-only
container written to the raw sectors, and u-boot proper as a separate
`u-boot.itb` on the boot partition. LmP chooses that deliberately:

    lmp-machine-custom.inc:355
        IMXBOOT_TARGETS:mx8mm-nxp-bsp = "flash_evk_spl"

The flashing tool cannot use it. `uuu -b emmc_all <_flash.bin> <_image>`
uploads one file and expects u-boot to be INSIDE it:

    SDP:  boot -f _flash.bin -scanlimited 0x800000
    SDPU: write -f _flash.bin -offset 0x57c00
    SDPV: write -f _flash.bin -skipspl -scanterm

Our SPL-only container is 213,504 bytes, which is 0x34200 - smaller than the
0x57c00 the script reads u-boot from. So the upload would run off the end of
the file. The size alone says it cannot work, which is worth noticing before
the attempt rather than after.

WHAT THIS ADDS. `flash_evk`, which the same makefile already defines and
which pulls in u-boot as well:

    soc.mak:219
        flash_evk: $(MKIMG) signed_hdmi_imx8m.bin u-boot-spl-ddr.bin u-boot.itb

The recipe loops over IMXBOOT_TARGETS and writes one container per target, so
the SPL-only one the board boots from is still built and still deployed. This
is additive: nothing the image uses changes, and a second file appears for
the flashing tool to use.

WHY AN APPEND, AND NOT AN ASSIGNMENT IN A CLASS. The first attempt set the
same machine override from a class, on the belief that a class inherited
through INHERIT is parsed after the configuration files and would therefore
be the last assignment. **That is backwards**, and bitbake says so when
asked:

    # $IMXBOOT_TARGETS [11 operations]
    #   override[mx8mm-nxp-bsp]:set  build/classes/...bbclass:11   <- first
    #   override[mx8mm-nxp-bsp]:set  lmp-machine-custom.inc:355    <- wins

The class is applied and then overwritten by the machine configuration. An
append is not ordered against those sets at all: it is applied to whatever
value the overrides resolve to, so it survives regardless of who assigned
last. That also means this adds a target rather than restating the list, so
if the platform ever changes its own choice the change is inherited instead
of silently masked.

`bitbake -e <recipe>` prints every operation on a variable with the file and
line that performed it. Reaching for that first would have replaced two
rounds of reasoning about parse order with one command.

VERIFY BY PARSE, THEN BY ARTIFACT. The variable must list both targets, and
then both containers must actually appear - with the combined one larger than
the 0x57c00 offset, or it still cannot be flashed:

    bitbake -e imx-boot | grep -E "^IMXBOOT_TARGETS="
    ls -l deploy/images/portenta-x8/imx-boot-portenta-x8-emmc.bin-*
"""

import argparse
import io
import os
import sys

BUILD = os.path.expanduser("~/lmp/build")
LOCAL_CONF = os.path.join(BUILD, "conf/local.conf")
CLASS_DIR = os.path.join(BUILD, "classes")
CLASS_NAME = "imxboot-combined"
CLASS_FILE = os.path.join(CLASS_DIR, CLASS_NAME + ".bbclass")

MARK = "# --- combined boot container (kernel/add_combined_boot_container.py) ---"
END = "# --- end combined boot container ---"

OVERRIDE = "mx8mm-nxp-bsp"
SPL_ONLY = "flash_evk_spl"
COMBINED = "flash_evk"

CONF_BLOCK = [
    MARK,
    "# An APPEND, not an assignment: a class inherited through INHERIT is",
    "# parsed BEFORE the machine configuration, so setting the same override",
    "# there is overwritten. An append is applied to whatever the overrides",
    "# resolve to, so it survives whoever assigned last.",
    'INHERIT += "%s"' % CLASS_NAME,
    END,
]

CLASS_TEXT = """\
# Written by kernel/add_combined_boot_container.py. Do not edit by hand.
#
# Keeps the SPL-only container the board boots from, and adds the combined
# SPL + u-boot one, which is the only form `uuu -b emmc_all` can upload: that
# script reads u-boot out of the SAME file at offset 0x57c00, and the
# SPL-only container is smaller than that offset.
#
# This APPENDS rather than assigning. A class inherited through INHERIT is
# parsed before the machine configuration, so an assignment here would be
# overwritten by it - confirmed with `bitbake -e imx-boot`, which lists every
# operation on a variable and the line that performed it. An append is
# applied to the resolved value instead, so it does not race the machine, and
# it adds a target rather than restating the platform's own choice.

IMXBOOT_TARGETS:append:%(override)s = " %(combined)s"
""" % {"override": OVERRIDE, "combined": COMBINED}


def strip_block(lines):
    try:
        i = lines.index(MARK)
    except ValueError:
        return lines, False
    j = i
    while j < len(lines) and lines[j] != END:
        j += 1
    if j >= len(lines):
        return lines, False
    if i > 0 and lines[i - 1] == "":
        i -= 1
    return lines[:i] + lines[j + 1:], True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    ap.add_argument("--revert", action="store_true",
                    help="build only the SPL-only container again")
    args = ap.parse_args()

    if not os.path.isfile(LOCAL_CONF):
        print("missing %s" % LOCAL_CONF, file=sys.stderr)
        return 2

    lines = io.open(LOCAL_CONF, encoding="utf-8",
                    errors="replace").read().splitlines()
    lines, had = strip_block(lines)

    if args.revert:
        if not had and not os.path.isfile(CLASS_FILE):
            print("not applied - nothing to revert")
            return 0
        if args.check:
            print("would remove the INHERIT line and delete %s" % CLASS_FILE)
            return 0
        io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
            "\n".join(lines) + "\n")
        if os.path.isfile(CLASS_FILE):
            os.remove(CLASS_FILE)
        print("reverted: only %s will be built" % SPL_ONLY)
        return 0

    if args.check:
        print("would write class: %s" % CLASS_FILE)
        for l in CLASS_TEXT.splitlines():
            print("    " + l)
        print()
        print("would %s in %s:" % ("replace" if had else "add", LOCAL_CONF))
        for l in CONF_BLOCK:
            print("    " + l)
        return 0

    if not os.path.isdir(CLASS_DIR):
        os.makedirs(CLASS_DIR)
    io.open(CLASS_FILE, "w", encoding="utf-8", newline="").write(CLASS_TEXT)
    io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
        "\n".join(lines + [""] + CONF_BLOCK) + "\n")

    print("will build both containers: %s %s" % (SPL_ONLY, COMBINED))
    print("  class:      %s" % CLASS_FILE)
    print("  local.conf: INHERIT += \"%s\"" % CLASS_NAME)
    print()
    print("Confirm the parse, then the artifact sizes:")
    print("    bitbake -e imx-boot | grep -E '^IMXBOOT_TARGETS='")
    return 0


if __name__ == "__main__":
    sys.exit(main())
