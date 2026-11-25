#!/usr/bin/env python3
"""Leave the Xenomai 4 userspace out while its upstream host is down.

SPDX-License-Identifier: MIT

    defer_xenomai4_userspace.py [--check] [--revert]

THE FAILURE, AND IT IS NOT OURS.

    ERROR: xenomai4-git-r0 do_fetch: Fetcher failure ... git clone --bare
        --mirror https://source.denx.de/Xenomai/xenomai4/libevl.git
        failed with exit code 128, no output

`exit code 128, no output` says nothing on its own, so the host was asked
directly:

    $ curl -o /dev/null -w "%{http_code}" https://source.denx.de/
    502

    $ git ls-remote https://source.denx.de/Xenomai/xenomai4/libevl.git
    remote: GitLab is not responding
    fatal: ... The requested URL returned error: 502

An upstream outage. Nothing in this build is wrong and retrying the fetch
changed nothing.

WHAT IS BEING LEFT OUT, AND WHAT IS NOT. `lmp-feature-xeno4.inc` does exactly
one thing:

    CORE_IMAGE_BASE_INSTALL += " xenomai4 "

That package is the EVL userspace library - the headers and library an
application links against to run on the dual kernel. **The kernel is
untouched.** Its provider comes from PREFERRED_PROVIDER_virtual/kernel, not
from this feature, and the kernel recipe declares no
REQUIRED_MACHINE_FEATURES, so EVL, Dovetail and the interrupt pipeline are
all still in the image. So is `pkt_dump`, which lives in the x8h7 kernel
module and links against nothing from this package.

What is given up is the ability to BUILD AND RUN EVL applications on the
board. That is needed for the real-time work this platform is for, and it is
not needed for the measurement this image was built to make - watching what
the link's master actually samples.

WHY THE PACKAGE AND NOT THE MACHINE FEATURE. Dropping `xeno4` from
MACHINE_FEATURES would also work and would cost much more: that variable is
read by recipes across the whole build, so changing it changes their task
signatures and provokes a wide rebuild for what is a one-package problem.
Removing the single package touches the image recipe alone.

WHEN THE HOST COMES BACK, run with --revert and rebuild. Only that package
and the image are rebuilt, because nothing else was changed.

THIS CHANGES BUILD CONFIGURATION ONLY, so it proves nothing about the image.
Confirm against the image's real install list, and confirm the kernel side
survived:

    bitbake -e lmp-base-console-image | grep -E "^CORE_IMAGE_BASE_INSTALL="
    bitbake -e virtual/kernel | grep -E "^PREFERRED_PROVIDER"
"""

import argparse
import io
import os
import sys

LOCAL_CONF = os.path.expanduser("~/lmp/build/conf/local.conf")

MARK = "# --- defer the Xenomai 4 userspace (kernel/defer_xenomai4_userspace.py) ---"
END = "# --- end defer the Xenomai 4 userspace ---"

BLOCK = [
    MARK,
    "# Its upstream host returns 502, so libevl cannot be fetched. This drops",
    "# the EVL userspace library ONLY. The dual kernel itself comes from",
    "# PREFERRED_PROVIDER_virtual/kernel and is unaffected, as is pkt_dump,",
    "# which lives in the x8h7 kernel module.",
    "#",
    "# Removing the xeno4 MACHINE_FEATURE instead would rebuild much of the",
    "# image, because that variable is read all over the build.",
    'CORE_IMAGE_BASE_INSTALL:remove = "xenomai4"',
    END,
]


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
                    help="put the userspace package back")
    args = ap.parse_args()

    if not os.path.isfile(LOCAL_CONF):
        print("missing %s" % LOCAL_CONF, file=sys.stderr)
        return 2

    lines = io.open(LOCAL_CONF, encoding="utf-8",
                    errors="replace").read().splitlines()
    lines, had = strip_block(lines)

    if args.revert:
        if not had:
            print("not deferred - nothing to revert")
            return 0
        if args.check:
            print("would restore the Xenomai 4 userspace package")
            return 0
        io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
            "\n".join(lines) + "\n")
        print("restored: xenomai4 will be installed again")
        print("rebuild the image; expect it to fetch libevl")
        return 0

    if args.check:
        print("file: %s" % LOCAL_CONF)
        print("already present, would be replaced" if had else "would add")
        for l in BLOCK:
            print("    " + l)
        return 0

    io.open(LOCAL_CONF, "w", encoding="utf-8", newline="").write(
        "\n".join(lines + [""] + BLOCK) + "\n")

    print("deferred the Xenomai 4 userspace package")
    print("  the dual kernel and pkt_dump are unaffected")
    print("  undo with --revert once the upstream host answers")
    return 0


if __name__ == "__main__":
    sys.exit(main())
