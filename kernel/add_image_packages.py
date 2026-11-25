#!/usr/bin/env python3
"""Add the packages the board turned out to need. No root needed.

SPDX-License-Identifier: MIT

    add_image_packages.py [--check] [--revert]

WHY EACH ONE, AND HOW IT WAS FOUND. Every entry here is a gap the hardware
exposed, not a guess at what might be useful.

  lmp-device-tree
      THE ONE THAT MATTERS. The x8h7 bridge device is not in the base device
      tree; it comes from the ov_som_x8h7 overlay. u-boot loads overlays from
      the ROOTFS:

          ovlload=ext4load  ovltype=mmc  ovlpart=2  ovlpath=/boot/devicetree

      and `som_ovl` in the boot script names ov_som_x8h7 among them. The
      first flashed image had NO /boot/devicetree at all - only Image - so no
      overlay was applied, the driver bound to nothing, and neither
      /dev/x8h7_ui nor /sys/kernel/x8h7_firmware existed. The device trees
      were built and deployed for the boot partition, but this package, which
      installs them into the rootfs, was never in the image.

      Proved by copying the 42 files by hand and rebooting: /dev/x8h7_ui
      appeared. This makes that permanent, because a hand copy does not
      survive the next flash.

  openocd
      The recovery path for the coprocessor. program.sh, program-h7.sh,
      reset.sh and openocd_script-imx_gpio.cfg are all installed and all
      drive openocd, which was absent - so the M7 could be neither inspected
      nor restored. The project's position is that reflashing the M7 from
      Linux over bit-banged debug pins is always available; without this
      binary that was not true.

  coreutils
      The image provides 185 commands from one busybox binary, whose options
      are a subset of the usual ones. `head -5` is rejected where `head -n 5`
      is accepted, and three diagnostic pipelines died that way - each taking
      its output with it, so a device-tree question went unanswered and was
      briefly mistaken for a missing node. The rootfs has 12.9 GB free.

  libubootenv-bin
      fw_printenv and fw_setenv. The boot environment decides which overlays
      are applied, and it could not be read or changed from the running
      system. The stock image had these; this one did not.

NOT INCLUDED: android-tools, for adb. The only recipe for it in these layers
sits under meta-clang/dynamic-layers/selinux, which activates on a distro
feature this build does not set, so requesting it would fail at dependency
resolution rather than simply be absent. Network access over ssh covers the
same need.

WHY ONE CHANGE AND ONE FLASH. Each of these was discovered separately while
the board was already running, and each on its own would justify a reflash.
Flashing costs erase cycles and bench time, so they are batched: one image,
one write, one verification pass.

VERIFY IN THE IMAGE, NOT HERE. This edits build configuration and proves
nothing about what gets installed. After the build, the directory that was
missing is the thing to look for, because it is the fix that matters:

    wic ls <image>.wic:2/boot/devicetree/ | grep x8h7
"""

import argparse
import io
import os
import sys

LOCAL_CONF = os.path.expanduser("~/lmp/build/conf/local.conf")

MARK = "# --- packages the board needed (kernel/add_image_packages.py) ---"
END = "# --- end packages the board needed ---"

PACKAGES = [
    ("lmp-device-tree", "the x8h7 overlay, without which the driver binds to nothing"),
    ("openocd", "the M7 recovery path; its scripts were present, the tool was not"),
    ("coreutils", "busybox options are a subset; diagnostics died on head -5"),
    ("libubootenv-bin", "fw_printenv/fw_setenv, to read and set the overlay list"),
]


def block():
    out = [MARK]
    for name, why in PACKAGES:
        out.append("# %-18s %s" % (name + ":", why))
    out.append('IMAGE_INSTALL:append = " %s"'
               % " ".join(n for n, _ in PACKAGES))
    out.append(END)
    return out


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
                    help="remove these packages again")
    args = ap.parse_args()

    if not os.path.isfile(LOCAL_CONF):
        print("missing %s" % LOCAL_CONF, file=sys.stderr)
        return 2

    lines = io.open(LOCAL_CONF, encoding="utf-8",
                    errors="replace").read().splitlines()
    lines, had = strip_block(lines)

    if args.revert:
        if not had:
            print("not applied - nothing to revert")
            return 0
        if args.check:
            print("would remove the package block")
            return 0
        io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
            "\n".join(lines) + "\n")
        print("removed the package block")
        return 0

    if args.check:
        print("file: %s" % LOCAL_CONF)
        print("already present, would be replaced" if had else "would add")
        for l in block():
            print("    " + l)
        return 0

    io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
        "\n".join(lines + [""] + block()) + "\n")

    print("replaced the package block" if had else "added %d packages"
          % len(PACKAGES))
    for name, _ in PACKAGES:
        print("  %s" % name)
    print()
    print("Confirm bitbake resolves them before building, because an")
    print("unresolvable name fails at dependency resolution with no task log:")
    print("    bitbake -g lmp-base-console-image >/dev/null && echo resolved")
    return 0


if __name__ == "__main__":
    sys.exit(main())
