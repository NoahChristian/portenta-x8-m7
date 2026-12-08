#!/usr/bin/env python3
"""Give the board a stable address and keep access across a flash.

SPDX-License-Identifier: MIT

    pin_board_identity.py --mac AA:BB:CC:11:22:33 --pubkey <path>
    pin_board_identity.py --check [...]
    pin_board_identity.py --revert

TWO PROBLEMS, BOTH COSTING BENCH TIME EVERY FLASH.

THE ADDRESS MOVES EVERY BOOT. The bootloader is built with

    CONFIG_NET_RANDOM_ETHADDR=y

from the vendor's own defconfig, so with no address configured it invents one
at each power-on and hands it to the kernel. Two consecutive boots produced
two different addresses, each with the locally-administered bit set - the
giveaway that they are generated rather than assigned. Every boot therefore
takes a new lease, and finding the board again meant scanning the subnet for
an open port. A fixed address makes it one known host.

The observed addresses are deliberately not recorded here. They identify a
unit on a particular network, and this file is read elsewhere; the fact that
they differed is the whole measurement, and the values add nothing to it.

ACCESS DOES NOT SURVIVE A FLASH. The authorized key lived in the rootfs, and
a flash replaces the rootfs, so it went with it. That cost a hand-pasted key
after the first flash and again after the second, both times discovered only
when a key-based connection was refused. Installing it from the build removes
the step entirely.

EVERY IMAGE THIS BUILD PRODUCES IS NOW CREDENTIAL-BEARING. The installation
runs from ROOTFS_POSTPROCESS_COMMAND, which fires for every image the build
makes, so from here on each .wic carries whoever's key was passed in. An
image handed to a colleague, attached to a bug report or published as a
demonstration grants that key's holder a login on the recipient's board, and
nothing in the build says so - the only thing that reveals it is looking,
with the wic ls line further down this file.

So: the key is per-person and per-bench, and an image built with one is not
a thing to pass around.

AND IF THIS PATTERN IS COPIED, COPY THE BOUNDARY WITH IT. What it
generalizes to is "bake a credential into an image at build time", and the
next step people take with that is a key whose private half is shared across
a team or a fleet. At that point one lost laptop is every unit, and there is
no revocation short of reflashing all of them. A fleet wants a per-unit key
or a provisioning step on first boot; a build-time constant is right only
while the audience is one bench and one person.

HOW THE ADDRESS IS SET, AND WHY THERE. `ethaddr` goes into uEnv.txt, which
the boot script reads first:

    fatload mmc ${mmcdev}:1 ${loadaddr} /uEnv.txt
    env import -t ${loadaddr} ${filesize}

so it is in the environment before anything needs it, and the bootloader
copies it into the kernel's device tree during boot. That is the vendor's own
mechanism rather than a new one, and it leaves CONFIG_NET_RANDOM_ETHADDR
alone - the random path stays as the fallback it was meant to be, and simply
stops being reached.

NO ADDRESS OR KEY IS WRITTEN INTO THIS FILE. Both are bench identifiers, so
they are arguments, and the example above is the documentation placeholder.
The values land in uEnv.txt.in on the build host and in a generated class,
neither of which is part of this repository.

CHOOSE A LOCALLY-ADMINISTERED ADDRESS - second hex digit 2, 6, A or E. Those
ranges are reserved for exactly this and cannot collide with a manufacturer
assignment.

VERIFY IN THE IMAGE, THEN ON THE BOARD. This edits build inputs and proves
nothing on its own:

    grep ethaddr deploy/images/portenta-x8/uEnv.txt
    wic ls <image>.wic:2/home/<login account>/.ssh/
    then, after flashing:  ip link show eth0   and a key-based login
"""

import argparse
import io
import os
import re
import shutil
import sys
import time

BUILD = os.path.expanduser("~/lmp/build")
LOCAL_CONF = os.path.join(BUILD, "conf/local.conf")
CLASS_DIR = os.path.join(BUILD, "classes")
CLASS_NAME = "pin-ssh-key"
CLASS_FILE = os.path.join(CLASS_DIR, CLASS_NAME + ".bbclass")

UENV = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/recipes-bsp/u-boot/u-boot-base-scr/"
    "portenta-mx8mm/uEnv.txt.in")

UENV_MARK = "# fixed hardware address, set by kernel/pin_board_identity.py"

CONF_MARK = "# --- authorized key in the image (kernel/pin_board_identity.py) ---"
CONF_END = "# --- end authorized key in the image ---"

MAC_RE = re.compile(r"^[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}$")

# The user the board logs in as.
USER = "fio"
UID = 1000


def conf_block():
    return [
        CONF_MARK,
        "# Installs an authorized key into the rootfs so a flash does not",
        "# take remote access with it.",
        'INHERIT += "%s"' % CLASS_NAME,
        CONF_END,
    ]


def class_text(pubkey):
    return """\
# Written by kernel/pin_board_identity.py. Do not edit by hand.
#
# A flash replaces the rootfs, so a key installed by hand is lost every time.
# This puts it in the image instead.

pin_ssh_key() {
    d=${IMAGE_ROOTFS}/home/%(user)s/.ssh
    install -d -m 700 $d
    printf '%%s\\n' '%(key)s' > $d/authorized_keys
    chmod 600 $d/authorized_keys
    chown -R %(uid)d:%(uid)d ${IMAGE_ROOTFS}/home/%(user)s/.ssh
    bbnote "pin-ssh-key: installed an authorized key for %(user)s"
}

ROOTFS_POSTPROCESS_COMMAND += "pin_ssh_key; "
""" % {"user": USER, "uid": UID, "key": pubkey}


def strip_conf(lines):
    try:
        i = lines.index(CONF_MARK)
    except ValueError:
        return lines, False
    j = i
    while j < len(lines) and lines[j] != CONF_END:
        j += 1
    if j >= len(lines):
        return lines, False
    if i > 0 and lines[i - 1] == "":
        i -= 1
    return lines[:i] + lines[j + 1:], True


def strip_uenv(lines):
    """Remove a previously written address block."""
    out, dropped = [], False
    skip_next = False
    for l in lines:
        if l == UENV_MARK:
            skip_next = True
            dropped = True
            continue
        if skip_next:
            skip_next = False
            continue
        out.append(l)
    return out, dropped


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mac", help="fixed address, e.g. AA:BB:CC:11:22:33")
    ap.add_argument("--pubkey", help="path to the public key to install")
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    ap.add_argument("--revert", action="store_true", help="undo both")
    args = ap.parse_args()

    if not args.revert and not args.mac and not args.pubkey:
        print("nothing to do: pass --mac, --pubkey, or --revert",
              file=sys.stderr)
        return 2

    # ---- the address, in uEnv.txt.in
    if args.mac or args.revert:
        if not os.path.isfile(UENV):
            print("missing %s" % UENV, file=sys.stderr)
            return 2
        lines = io.open(UENV, encoding="utf-8",
                        errors="replace").read().splitlines()
        lines, had = strip_uenv(lines)

        if args.mac:
            if not MAC_RE.match(args.mac):
                print("not an address: %r" % args.mac, file=sys.stderr)
                return 1
            second = args.mac[1].lower()
            if second not in "26ae":
                print("WARNING: %s is not locally administered (second hex"
                      % args.mac, file=sys.stderr)
                print("digit is not 2, 6, a or e), so it may collide with a",
                      file=sys.stderr)
                print("manufacturer assignment. Refusing.", file=sys.stderr)
                return 1
            lines = lines + [UENV_MARK, "ethaddr=%s" % args.mac]

        if args.check:
            print("uEnv.txt.in: %s" % ("would set ethaddr" if args.mac
                                       else "would remove ethaddr"))
        else:
            stamp = time.strftime("%Y%m%d-%H%M%S")
            shutil.copyfile(UENV, "%s.bak-%s" % (UENV, stamp))
            io.open(UENV, "w", encoding="utf-8", newline="").write(
                "\n".join(lines) + "\n")
            if args.mac:
                print("fixed the hardware address in uEnv.txt.in")
            elif had:
                print("removed the fixed address from uEnv.txt.in")

    # ---- the key, through a class
    if args.pubkey or args.revert:
        lines = io.open(LOCAL_CONF, encoding="utf-8",
                        errors="replace").read().splitlines()
        lines, had = strip_conf(lines)

        if args.revert:
            if args.check:
                print("local.conf: would remove the key block")
            else:
                io.open(LOCAL_CONF, "w", encoding="utf-8",
                        newline="").write("\n".join(lines) + "\n")
                if os.path.isfile(CLASS_FILE):
                    os.remove(CLASS_FILE)
                if had:
                    print("removed the authorized key from the image")
        else:
            if not os.path.isfile(args.pubkey):
                print("missing public key: %s" % args.pubkey, file=sys.stderr)
                return 2
            key = io.open(args.pubkey, encoding="utf-8").read().strip()
            if "\n" in key or not key.startswith("ssh-"):
                print("that does not look like a single public key line",
                      file=sys.stderr)
                return 1
            if "'" in key:
                print("the key contains a quote, which would break the",
                      file=sys.stderr)
                print("generated shell line. Refusing.", file=sys.stderr)
                return 1
            if args.check:
                print("local.conf: %s the key block"
                      % ("would replace" if had else "would add"))
                print("class:       %s" % CLASS_FILE)
            else:
                if not os.path.isdir(CLASS_DIR):
                    os.makedirs(CLASS_DIR)
                io.open(CLASS_FILE, "w", encoding="utf-8",
                        newline="").write(class_text(key))
                io.open(LOCAL_CONF, "w", encoding="utf-8",
                        newline="").write(
                    "\n".join(lines + [""] + conf_block()) + "\n")
                print("the authorized key will be installed into the image")

    if not args.check:
        print()
        print("Check the build inputs, then the image, then the board:")
        print("    grep ethaddr ~/lmp/build/deploy/images/portenta-x8/uEnv.txt")
        print("    wic ls <image>.wic:2/home/%s/.ssh/" % USER)
    return 0


if __name__ == "__main__":
    sys.exit(main())
