#!/bin/bash
# SPDX-License-Identifier: MIT
#
# Cross-compile kernel/x8h7_host/ against the image's own kernel build tree,
# without a bitbake run. Runs in the image build's WSL distribution.
#
#   bash kernel/build_x8h7_host.sh [module ...]     default: every module
#
# The modules land in $OUT (default ~/x8h7_host-build). The image's kernel
# has module signing off, so these load as built; check before relying on it:
#   grep CONFIG_MODULE_SIG "$KBA/.config"
#
# W=1 is on: a warning in a kernel module is read, not scrolled past.

set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
LMP=${LMP:-$HOME/lmp/build/tmp-lmp_base}
KSRC=${KSRC:-$LMP/work-shared/portenta-x8/kernel-source}
KBA=${KBA:-$LMP/work-shared/portenta-x8/kernel-build-artifacts}
CC_DIR=${CC_DIR:-$LMP/sysroots-components/x86_64/gcc-cross-aarch64/usr/bin/aarch64-lmp-linux}
OUT=${OUT:-$HOME/x8h7_host-build}

for d in "$KSRC" "$KBA" "$CC_DIR"; do
	[ -d "$d" ] || { echo "missing: $d" >&2; exit 2; }
done

# A copy, so the build writes nothing into the Windows tree.
rm -rf "$OUT"
mkdir -p "$OUT"
cp "$HERE"/x8h7_host/*.c "$HERE"/x8h7_host/*.h "$HERE"/x8h7_host/Makefile "$OUT"/

if [ $# -gt 0 ]; then
	objs=""
	for m in "$@"; do objs="$objs $m.o"; done
	sed -i '/^obj-m/d' "$OUT/Makefile"
	sed -i "1i obj-m :=$objs" "$OUT/Makefile"
fi

BIN_DIR=${BIN_DIR:-$LMP/sysroots-components/x86_64/binutils-cross-aarch64/usr/bin/aarch64-lmp-linux}
[ -d "$BIN_DIR" ] || { echo "missing: $BIN_DIR" >&2; exit 2; }

# The cross gcc runs a bare `as`, which would be the host's x86 assembler.
# A directory first on PATH naming the cross one under that name fixes it.
SHIM="$OUT/.bin"
mkdir -p "$SHIM"
for t in as ld; do ln -sf "$BIN_DIR/aarch64-lmp-linux-$t" "$SHIM/$t"; done

export PATH="$SHIM:$CC_DIR:$BIN_DIR:$PATH"
make -C "$KSRC" O="$KBA" M="$OUT" ARCH=arm64 \
	CROSS_COMPILE=aarch64-lmp-linux- W=1 modules
ls -l "$OUT"/*.ko
