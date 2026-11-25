#!/usr/bin/env python3
"""Declare the xeno4 machine feature, the way LmP expects. No root needed.

SPDX-License-Identifier: MIT

THE FAILURE THIS FIXES.

    ERROR: Nothing RPROVIDES 'xenomai4'
    xenomai4 was skipped: missing required machine feature 'xeno4'
        (not in MACHINE_FEATURES)
    ERROR: Required build target 'lmp-base-console-image' has no buildable
        providers.

WHAT I HAD DONE WRONG. `IMAGE_INSTALL:append = " xenomai4"` asked for the
Xenomai 4 userspace package directly. But `xenomai4_git.bb` declares

    REQUIRED_MACHINE_FEATURES = "xeno4"

so the recipe refuses to build until the machine declares that feature. The
result is a hard dependency on something BitBake is forbidden to produce,
which fails at dependency resolution rather than at compile time - no task
log, which is why the usual "read the failing task" approach finds nothing.

THE RIGHT MECHANISM. `lmp-base-console-image.bb` already contains

    require ${@bb.utils.contains('MACHINE_FEATURES', 'xeno4',
                                 'lmp-feature-xeno4.inc', '', d)}

and that include adds `xenomai4` to `CORE_IMAGE_BASE_INSTALL`. So declaring
the feature both satisfies the recipe's gate AND installs the package. The
manual `IMAGE_INSTALL` line then has nothing left to do, and is removed so
there is one mechanism rather than two that must agree.

WHAT THIS DOES NOT CHANGE. Nothing in meta-lmp keys the KERNEL provider off
this feature - checked before assuming it. So
`PREFERRED_PROVIDER_virtual/kernel:mx8mm-nxp-bsp` is still required and stays.
The feature selects the userspace; the provider selects the kernel; they are
independent and both are needed.
"""

import io
import os
import sys

FEATURE = 'MACHINE_FEATURES:append = " xeno4"'
OLD_INSTALL = 'IMAGE_INSTALL:append = " xenomai4"'

NOTE = """
# The Xenomai 4 userspace is gated behind a machine feature: xenomai4_git.bb
# declares REQUIRED_MACHINE_FEATURES = "xeno4". Declaring the feature also
# makes lmp-base-console-image.bb pull in lmp-feature-xeno4.inc, which adds
# the package itself - so this one line replaces an explicit IMAGE_INSTALL
# entry. See kernel/enable_xeno4_feature.py.
#
# This does NOT select the kernel. Nothing in meta-lmp keys the kernel
# provider off this feature, so PREFERRED_PROVIDER_virtual/kernel above is
# still doing that job.
"""


def main(argv):
    conf = argv[1] if len(argv) > 1 else os.path.expanduser(
        "~/lmp/build/conf/local.conf")

    if not os.path.isfile(conf):
        print("not found: %s" % conf, file=sys.stderr)
        return 2

    text = io.open(conf, encoding="utf-8").read()
    changed = []

    # Replace the direct package request with the feature declaration, so the
    # package arrives through the mechanism that also satisfies its gate.
    #
    # LINE-WISE, AND ONLY WHERE THE LINE IS NOT ALREADY COMMENTED. This was a
    # substring test, which matched the commented-out copy this script had
    # written itself: every re-run prefixed another "# ", added one more line
    # to local.conf, and reported a change it had not needed to make. Found
    # by kernel/apply_local_fixes.py, which runs each step twice. A tree that
    # ran the old version more than once carries one stray comment line per
    # extra run; they are comments, so the build has always ignored them.
    lines = text.splitlines(keepends=True)
    for i, line in enumerate(lines):
        if line.lstrip().startswith(OLD_INSTALL):
            lines[i] = ("# superseded by the xeno4 machine feature below:\n"
                        "# " + line)
            text = "".join(lines)
            changed.append("commented out the direct IMAGE_INSTALL request")
            break

    if FEATURE not in text:
        text = text.rstrip("\n") + "\n" + NOTE + FEATURE + "\n"
        changed.append("declared MACHINE_FEATURES xeno4")

    if not changed:
        print("already configured")
    else:
        io.open(conf, "w", encoding="utf-8", newline="").write(text)
        for c in changed:
            print("done: " + c)

    print()
    print("=== the relevant settings now")
    for line in io.open(conf, encoding="utf-8"):
        s = line.strip()
        if ("MACHINE_FEATURES" in s or "xenomai4" in s
                or "PREFERRED_PROVIDER_virtual/kernel" in s):
            print("  " + s)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
