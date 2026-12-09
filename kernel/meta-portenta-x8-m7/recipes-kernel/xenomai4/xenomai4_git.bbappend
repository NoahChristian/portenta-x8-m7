# SPDX-License-Identifier: MIT
#
# The Xenomai 4 userspace from its current host. source.denx.de answers only
# browsers, so an automated fetch fails there, and its owner entered
# liquidation in July 2025. Same branch and revision; the pinned revision
# was confirmed present on GitLab and reachable from that branch.

SRC_URI = "git://gitlab.com/Xenomai/xenomai4/libevl.git;protocol=https;branch=${SRCBRANCH}"
