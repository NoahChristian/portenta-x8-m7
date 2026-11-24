#!/bin/bash
# Add the two layers the public Linux microPlatform manifest does not carry.
# Runs in WSL2, needs no root.
#
# SPDX-License-Identifier: MIT
#
# The manifest brings LmP itself plus arm, intel, raspberrypi and yocto board
# support. The Portenta X8 needs two more:
#
#   meta-freescale          i.MX 8M Mini support, and the proprietary memory
#                           training firmware the part cannot boot without
#   meta-partner-arduino    conf/machine/portenta-x8.conf - nothing else
#                           provides this machine
#
# BOTH ARE PINNED TO kirkstone, because meta-partner-arduino says it only goes
# that far:
#
#   LAYERSERIES_COMPAT_meta-partner-arduino = "dunfell gatesgarth hardknott kirkstone"
#
# DELIBERATELY DOES NOT ACCEPT THE MEMORY TRAINING LICENSE. The build will
# refuse until `ACCEPT_FSL_EULA = "1"` appears in conf/local.conf, and that is
# a license a person accepts for themselves - see kernel/README.md. Setting it
# here would be accepting it on somebody's behalf.

set -euo pipefail

WORK="${WORK:-$HOME/lmp}"
cd "$WORK/layers"

clone_layer() {
	local name="$1" url="$2" branch="$3"
	if [ -d "$name" ]; then
		echo "--- $name already present"
		return
	fi
	echo "--- cloning $name ($branch)"
	git clone -q --branch "$branch" --single-branch "$url" "$name"
}

clone_layer meta-freescale \
	https://github.com/Freescale/meta-freescale kirkstone
clone_layer meta-freescale-3rdparty \
	https://github.com/Freescale/meta-freescale-3rdparty kirkstone
clone_layer meta-partner-arduino \
	https://github.com/arduino/meta-partner-arduino main

echo
echo "=== what each layer declares it is compatible with"
for l in meta-freescale meta-freescale-3rdparty meta-partner-arduino; do
	printf '%-26s ' "$l"
	grep -h "LAYERSERIES_COMPAT" "$l/conf/layer.conf" 2>/dev/null | head -1 || echo "(none)"
done

echo
echo "=== does the machine now exist?"
find . -name 'portenta-x8.conf' 2>/dev/null

echo
echo "=== the x8h7 recipe, and the revision it pins"
find . -name 'x8h7.bb' 2>/dev/null
grep -h "SRCREV\|SRC_URI" ./meta-partner-arduino/recipes-kernel/kernel-modules/x8h7.bb 2>/dev/null

echo
echo "=== the memory training firmware this machine requires"
grep -h "DDR_FIRMWARE_NAME" ./meta-partner-arduino/conf/machine/include/portenta-mx8mm.inc 2>/dev/null

echo
echo "LAYERS READY. The build is still gated on two things a person must do:"
echo "  1. the privileged package install   (kernel/lmp_setup.sh)"
echo "  2. ACCEPT_FSL_EULA = \"1\"            (kernel/README.md explains it)"
