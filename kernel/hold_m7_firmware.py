#!/usr/bin/env python3
"""Stop the image reflashing the M7 on first boot, without losing the modules.

SPDX-License-Identifier: MIT

    hold_m7_firmware.py [--check] [--release]

WHAT HAPPENS WITHOUT THIS. `stm32h7-program.service` runs at
sysinit.target, before docker.service. `program-h7.sh` compares the version
the M7 reports through /sys/kernel/x8h7_firmware/version against the string
embedded at offset 0x40000 of the firmware image the rootfs carries, and on
ANY difference runs OpenOCD and reflashes the M7:

    on the board now:  0.0.2-next-0980463-20221013
    in this build:     0.0.5-next-53df799-20250314:072359

So booting the new image moves the M7 at the same moment the kernel moves.
That is the vendor's supported behavior and it keeps the pair consistent. It
is wrong for THIS image, because the question this kernel was built to answer
is which side of the link rejects a header, and the M7 is one of the two
sides. Changing both at once answers nothing. Holding the M7 keeps the
behavior under investigation intact and leaves the upgrade available later as
a deliberate, separate experiment.

WHY NOT MASK THE SERVICE, WHICH IS THE OBVIOUS ANSWER. Because the unit does
three things, and only the middle one flashes:

    ExecStartPre=/bin/sh /usr/arduino/extra/load_modules_pre.sh
    ExecStart=/bin/sh /usr/arduino/extra/program-h7.sh
    ExecStartPost=/bin/sh /usr/arduino/extra/load_modules_post.sh

Those two scripts are THE ONLY THING THAT LOADS THE x8h7 MODULES. They
`insmod` by explicit path rather than relying on autoload, so nothing else
brings them in:

    pre:   x8h7_drv.ko  <- the core driver, which carries pkt_dump
           x8h7_h7.ko
    post:  industrialio, x8h7_can, x8h7_gpio, x8h7_adc, x8h7_rtc,
           x8h7_pwm, x8h7_uart, x8h7_ui.ko  <- /dev/x8h7_ui

Masking the unit would therefore remove pkt_dump and /dev/x8h7_ui - both
instruments this image exists to provide - while appearing to do nothing but
prevent a flash. This was checked by reading those scripts, because the unit
file alone makes masking look harmless.

WHAT THIS DOES INSTEAD. A systemd drop-in that empties ExecStart and nothing
else. ExecStartPre and ExecStartPost are untouched, so every module still
loads in the same order; only the flashing step is replaced. An empty
`ExecStart=` resets the list, and one harmless command is supplied after it
because a service needs something to run.

It lands beside the unit, under ${systemd_system_unitdir}. Confirmed in the
built image at
/usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf, 341 bytes,
with the expected empty `ExecStart=`. That is the vendor drop-in directory
rather than the administrator one under /etc; systemd reads both, and the
only difference is precedence - an /etc drop-in added later would override
this one.

WHY A CLASS AND NOT JUST local.conf. The first version of this put the shell
function straight into local.conf and bitbake refused to parse the file:

    ParseError at local.conf:223: unparsed line: 'hold_m7_autoflash() {'

local.conf is read by ConfHandler, which accepts variable assignments and
nothing else; shell functions belong to files read by BBHandler - .bb,
.bbclass, .inc. The build directory is itself on BBPATH, so a class dropped
in build/classes is found by name, and `INHERIT` is an ordinary variable
assignment and so is legal in local.conf. That split is why this script
writes two things rather than one.

IF THE UNIT IS NOT IN THE IMAGE the class warns through bbwarn instead of
quietly writing a drop-in for a service that is not there. A hold that held
nothing silently would let the M7 be reflashed on first boot by an image
whose build reported success, and the reflash would be blamed on the board.

TO RELEASE THE HOLD: run with --release and rebuild the image. The M7 will
then be reflashed on the next boot, which is the vendor's behavior. Do that
as its own change, with the link measured before and after.

VERIFY IT IN THE IMAGE, NOT HERE. This script edits build configuration; it
proves nothing about the rootfs. After the image builds, find the drop-in
under the image's rootfs and read it. Then on the booted board, confirm BOTH
halves - `systemctl cat stm32h7-program.service` shows the drop-in, and
`lsmod | grep x8h7` shows the modules loaded anyway.
"""

import argparse
import io
import os
import sys

BUILD = os.path.expanduser("~/lmp/build")
LOCAL_CONF = os.path.join(BUILD, "conf/local.conf")
CLASS_DIR = os.path.join(BUILD, "classes")
CLASS_NAME = "hold-m7"
CLASS_FILE = os.path.join(CLASS_DIR, CLASS_NAME + ".bbclass")

MARK = "# --- hold the M7 firmware (see kernel/hold_m7_firmware.py) ---"
END = "# --- end hold the M7 firmware ---"

UNIT = "stm32h7-program.service"

CONF_BLOCK = [
    MARK,
    "# The class lives in build/classes because local.conf cannot hold a",
    "# shell function - ConfHandler takes assignments only. INHERIT is an",
    "# assignment, so it is legal here, and the build directory is on",
    "# BBPATH so the class is found by name.",
    'INHERIT += "%s"' % CLASS_NAME,
    END,
]

# Shell variables are written WITHOUT braces throughout: bitbake expands
# ${...} at parse time, so ${dir} would be eaten before the shell ever saw
# it. Only genuine bitbake variables get braces.
CLASS_TEXT = """\
# Written by kernel/hold_m7_firmware.py. Do not edit by hand.
#
# Empties ONLY ExecStart of %(unit)s, so the M7 is not
# reflashed on first boot. ExecStartPre and ExecStartPost are deliberately
# left alone: they are the only thing that loads the x8h7 modules, including
# the core driver carrying pkt_dump and the one that creates /dev/x8h7_ui.
# Masking the unit instead would remove both instruments.

hold_m7_autoflash() {
    unit=${IMAGE_ROOTFS}${systemd_system_unitdir}/%(unit)s
    if [ ! -e $unit ]; then
        bbwarn "hold-m7: %(unit)s is not in this image, so nothing was held"
        return 0
    fi
    dropin=$unit.d
    install -d $dropin
    printf '%%s\\n' \\
        '[Service]' \\
        '# Local policy: hold the M7 at the firmware it is already running,' \\
        '# so the kernel can be changed without also changing the M7.' \\
        '# Written by the hold-m7 class; remove it and rebuild to restore' \\
        '# the vendor behavior of reflashing on a version mismatch.' \\
        'ExecStart=' \\
        'ExecStart=/bin/echo stm32h7: automatic reflash held by local policy' \\
        > $dropin/hold-m7.conf
    bbnote "hold-m7: wrote $dropin/hold-m7.conf"
}

ROOTFS_POSTPROCESS_COMMAND += "hold_m7_autoflash; "
""" % {"unit": UNIT}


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
    ap.add_argument("--release", action="store_true",
                    help="remove the hold, restoring vendor behavior")
    args = ap.parse_args()

    if not os.path.isfile(LOCAL_CONF):
        print("missing %s" % LOCAL_CONF, file=sys.stderr)
        return 2

    text = io.open(LOCAL_CONF, encoding="utf-8", errors="replace").read()
    lines = text.splitlines()
    lines, had = strip_block(lines)

    if args.release:
        if not had and not os.path.isfile(CLASS_FILE):
            print("no hold was in place - nothing to release")
            return 0
        if args.check:
            print("would remove the INHERIT line and delete %s" % CLASS_FILE)
            return 0
        io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
            "\n".join(lines) + "\n")
        if os.path.isfile(CLASS_FILE):
            os.remove(CLASS_FILE)
        print("released the hold: the M7 will be reflashed on next boot")
        print("rebuild the image for this to take effect")
        return 0

    new = lines + [""] + CONF_BLOCK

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
        "\n".join(new) + "\n")

    print("replaced the existing hold" if had else "holding the M7 firmware")
    print("  class:      %s" % CLASS_FILE)
    print("  local.conf: INHERIT += \"%s\"" % CLASS_NAME)
    print("  only ExecStart of %s is emptied" % UNIT)
    print("  the module-loading steps are untouched")
    print()
    print("This changed build configuration only. Confirm bitbake accepts it")
    print("and registers the hook, then verify in the built rootfs:")
    print("    bitbake -e lmp-base-console-image | grep hold_m7_autoflash")
    return 0


if __name__ == "__main__":
    sys.exit(main())
