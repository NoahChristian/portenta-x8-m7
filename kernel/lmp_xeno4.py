#!/usr/bin/env python3
"""Select the Xenomai 4 kernel and its userspace. Runs in WSL2, no root.

SPDX-License-Identifier: MIT

Written as a Python file run by path rather than a shell one-liner, because
every attempt at inline configuration in this project has lost its quoting
between the outer shell and WSL - four times, including one that reported
eleven missing tools as present.
"""

import os
import sys

BLOCK = '''
# ---- Xenomai 4 real-time kernel ----
#
# Chosen on 2026-11-24. Arduino support exactly one real-time path on this
# board and it is this one: their layer carries
# `linux-lmp-fslc-imx-xeno4_%.bbappend` and has NO append for
# `linux-lmp-fslc-imx-rt`, so the preemption-based kernel would build with
# none of this board's patches.
#
# WHAT THIS GIVES UP, AND IT IS NOT NOTHING. The xeno4 recipe `include`s
# `linux-lmp-fslc-imx_6.1.bb`, but a bbappend matches on recipe NAME - so
# Arduino's append to the plain kernel does not apply here. The plain kernel
# gets patches this one does not, and one of them matters directly:
#
#   0001-spi-test.patch        disables direct memory access on the
#                              controller's serial interface and stubs out the
#                              framework's chip-select handler
#   DVFS-0001-...              voltage and frequency scaling
#   PCIE-0001-...              peripheral express fix
#   QUECTEL-0001-...           modem support
#
# So on this kernel the link should behave DIFFERENTLY: the controller will
# use its engine rather than feeding the queue a word at a time, and
# chip-select goes back to framework handling. That removes the inter-byte
# gaps measured at about 1.79 microseconds per byte - and it also changes the
# chip-select framing the coprocessor firmware takes its phase boundaries
# from. Better or worse is an open question, which is the point of trying it.
#
# The fallback is the plain kernel with all of those patches, decided in
# advance: if the link cannot be made to work here, go back to
# `linux-lmp-fslc-imx` and revisit real-time afterwards.
# THE OVERRIDE SUFFIX IS LOAD-BEARING. Setting the plain variable does not
# work: meta-lmp-bsp sets an override-qualified value for this silicon,
#
#   lmp-machine-custom.inc:354
#     PREFERRED_PROVIDER_virtual/kernel:mx8mm-nxp-bsp ?= "linux-lmp-fslc-imx"
#
# and an override-qualified assignment beats an unqualified one whatever the
# operator - so their `?=` won over a plain `=` here and bitbake reported
# "Nothing PROVIDES linux-lmp-fslc-imx-xeno4" while insisting the way to fix
# it was to set exactly what had already been set. Matching the override is
# what actually changes the choice.
PREFERRED_PROVIDER_virtual/kernel:mx8mm-nxp-bsp = "linux-lmp-fslc-imx-xeno4"

# The co-kernel's userspace libraries and tools. LmP keeps these in an image
# feature that only its own console image requires, so for a different image
# target they are asked for directly.
IMAGE_INSTALL:append = " xenomai4"
'''

MARK = "# ---- Xenomai 4 real-time kernel ----"


def main(argv):
    conf = argv[1] if len(argv) > 1 else os.path.expanduser(
        "~/lmp/build/conf/local.conf")

    if not os.path.isfile(conf):
        print(f"not found: {conf}", file=sys.stderr)
        return 2

    with open(conf, encoding="utf-8") as fh:
        text = fh.read()

    if MARK in text:
        print("already selected")
    else:
        with open(conf, "a", encoding="utf-8", newline="") as fh:
            fh.write(BLOCK)
        print("Xenomai 4 selected")

    with open(conf, encoding="utf-8") as fh:
        for line in fh:
            s = line.strip()
            if s.startswith(("PREFERRED_PROVIDER_virtual/kernel",
                             "IMAGE_INSTALL:append",
                             "ACCEPT_FSL_EULA",
                             "EXTRA_OEMAKE:append:pn-x8h7",
                             "MACHINE", "DISTRO")):
                print("  " + s)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
