#!/bin/bash
# Add the one layer the public manifest does not carry. No root needed.
#
# SPDX-License-Identifier: MIT
#
# ONLY ONE, AND THAT CORRECTION COST A BUILD. An earlier version of this file
# also cloned meta-freescale and meta-freescale-3rdparty. Both are already
# brought down by LmP's manifest and listed through ${BSPLAYERS}, so adding
# them again produced:
#
#     ERROR: Found duplicated BBFILE_COLLECTIONS 'freescale-3rdparty',
#     check bblayers.conf or layer.conf to fix it.
#
# which stopped bitbake from parsing a single recipe. The giveaway was there
# at the time - the clone step printed "already present" for both - and it was
# read as reassurance rather than as the warning it was.
#
# meta-partner-arduino is genuinely absent from the manifest. It provides
# conf/machine/portenta-x8.conf, and nothing else does.
#
# PINNED TO main, which is where its kirkstone support lives:
#   LAYERSERIES_COMPAT_meta-partner-arduino = "dunfell gatesgarth hardknott kirkstone"

set -euo pipefail

WORK="${WORK:-$HOME/lmp}"
cd "$WORK/layers"

if [ -d meta-partner-arduino ]; then
	echo "--- meta-partner-arduino already present"
else
	echo "--- cloning meta-partner-arduino"
	git clone -q --branch main --single-branch \
		https://github.com/arduino/meta-partner-arduino meta-partner-arduino
fi

echo
echo "=== layers the manifest already provides (do NOT add these by hand)"
for l in meta-freescale meta-freescale-3rdparty; do
	if [ -d "$l" ]; then
		echo "  $l   present via the manifest"
	else
		echo "  $l   ABSENT - the manifest did not bring it, investigate"
	fi
done

echo
echo "=== compatibility"
for l in meta-freescale meta-partner-arduino; do
	printf '%-26s ' "$l"
	grep -h "LAYERSERIES_COMPAT" "$l/conf/layer.conf" 2>/dev/null | head -1 \
		|| echo "(none)"
done

echo
echo "=== the machine"
find . -name 'portenta-x8.conf' 2>/dev/null

echo
echo "=== the x8h7 recipe and the revision it pins"
grep -h "SRCREV" ./meta-partner-arduino/recipes-kernel/kernel-modules/x8h7.bb 2>/dev/null
