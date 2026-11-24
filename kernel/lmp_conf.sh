#!/bin/bash
# Create and configure the build directory. Runs in WSL2, needs no root.
#
# SPDX-License-Identifier: MIT
#
# Writing configuration needs none of the compilers, so this runs before the
# privileged package install and leaves only the compiling blocked on it.
#
# THE MEMORY TRAINING LICENSE IS ACCEPTED HERE because the owner of the
# hardware accepted it explicitly on 2026-11-24, having been shown the version
# and the clause that grants use but not redistribution. See kernel/README.md.
# Nothing in this script would be appropriate without that.

set -euo pipefail

WORK="${WORK:-$HOME/lmp}"
BUILDDIR="${BUILDDIR:-build}"

cd "$WORK"

echo "=== setup-environment ($BUILDDIR)"
set +u
MACHINE=portenta-x8 DISTRO=lmp-base . ./setup-environment "$BUILDDIR"
set -u

# setup-environment EXPORTS BUILDDIR as an absolute path, overwriting the
# value set above - so use it directly rather than prefixing $WORK again.
CONF="$BUILDDIR/conf"
test -d "$CONF" || { echo "no $CONF - setup-environment did not run"; exit 1; }

echo
echo "=== adding the one layer the manifest does not carry"
# Done by add_layer.py, which parses the assignment and rewrites it, rather
# than by a sed whose escaping produced a layer directory literally named
# backslash - and which was fixed in the generated FILE on one host while the
# generator kept producing it, so a clean host reproduced it exactly.
python3 "$WORK/add_layer.py" "$WORK/layers/meta-partner-arduino" 	"$CONF/bblayers.conf"

echo
echo "=== local.conf additions"
MARK="# ---- PortentaX8_BringUp additions ----"
if ! grep -q "$MARK" "$CONF/local.conf"; then
	{
		echo ""
		echo "$MARK"
		echo ""
		echo '# The memory controller on this part cannot bring LPDDR4 up without'
		echo '# NXP proprietary PHY training firmware. Accepted by the hardware owner'
		echo '# on 2026-11-24 (LA_OPT_NXP_Software_License v49 September 2023, see'
		echo '# kernel/NXP-EULA-v49-September-2023.txt). Section 2.2 grants use and'
		echo '# NOT redistribution of the resulting image.'
		echo 'ACCEPT_FSL_EULA = "1"'
		echo ""
		echo '# Turn on the x8h7 driver own packet dump. The source gates it with'
		echo '# a plain `#ifdef DEBUG` and ships that commented out, so defining it'
		echo '# through the module build flags needs no patch to their source:'
		echo '#   x8h7_drv.c:49   //#define DEBUG'
		echo '#   x8h7_drv.c:123  pkt_dump()   real'
		echo '#   x8h7_drv.c:167  pkt_dump()   empty stub'
		echo '# This is the whole reason for building an image: it prints the bytes'
		echo '# the application processor actually read off the link, which nothing'
		echo '# on the coprocessor side can observe.'
		echo 'EXTRA_OEMAKE:append:pn-x8h7 = " CFLAGS_MODULE=-DDEBUG"'
		echo ""
		echo '# Keep what was built, so a second build is minutes rather than hours.'
		echo 'INHERIT += "rm_work"'
		echo ''
		echo '# Parallelism is sized to AVAILABLE MEMORY, not to the core count.'
		echo '# These two multiply: BB_NUMBER_THREADS recipes may each spawn'
		echo '# PARALLEL_MAKE compilers. Setting both to the core count had the'
		echo '# memory killer terminate cc1plus while compiling LLVM, whose'
		echo '# heaviest translation units take a gigabyte or two each.'
		echo 'BB_NUMBER_THREADS = "10"'
		echo 'PARALLEL_MAKE = "-j 8"'
		echo 'PARALLEL_MAKE:pn-clang-native = "-j 5"'
		echo 'PARALLEL_MAKE:pn-clang = "-j 5"'
	} >> "$CONF/local.conf"
	echo "  written"
else
	echo "  already present"
fi

echo
echo "=== bblayers.conf"
grep -vE '^\s*#|^\s*$' "$CONF/bblayers.conf"

echo
echo "=== the additions, as they landed"
sed -n "/$MARK/,\$p" "$CONF/local.conf"

echo
echo "CONFIGURED. Still blocked on the privileged package install:"
echo "    ~/lmp/lmp_setup.sh"
echo "The kernel choice is deliberately NOT set - see kernel/README.md."
