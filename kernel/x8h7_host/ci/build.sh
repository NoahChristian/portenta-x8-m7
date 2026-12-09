#!/bin/bash
# Compile the nine host modules against the board's kernel, as continuous
# integration does. Fails on any compiler warning.
#
# SPDX-License-Identifier: MIT
#
#     bash kernel/x8h7_host/ci/build.sh [workdir]
#
# Needs git, make, bc, flex, bison, libssl-dev and gcc-aarch64-linux-gnu.
#
# THE KERNEL is the board's: the same source revision the image builds, and
# its configuration as built (portenta-x8-kernel.config beside this file,
# copied from the image build's deployed kernel-config). Only the compiler
# differs: the distribution's aarch64 cross-compiler, not the image's. CI runs
# this on Ubuntu 22.04, whose cross-compiler is GCC 11, the image's major
# version.
#
# modules_prepare does not build vmlinux, so there is no Module.symvers, and
# modpost cannot check symbols from the kernel; KBUILD_MODPOST_WARN turns
# that into notes. Symbols the modules share among themselves still resolve.

set -euo pipefail

KERNEL_GIT=https://github.com/foundriesio/linux.git
# SRCREV_machine of linux-lmp-fslc-imx-xeno4 6.1.24 in the pinned LmP.
KERNEL_REV=25aa4b67c7364c4e628b0ce2e12429b287937b76

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(dirname "$HERE")
WORK=${1:-$PWD/x8h7-ci}
MAKEARGS=(ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-)

mkdir -p "$WORK"
if [ ! -d "$WORK/linux/.git" ]; then
	git init -q "$WORK/linux"
	git -C "$WORK/linux" fetch -q --depth 1 "$KERNEL_GIT" "$KERNEL_REV"
	git -C "$WORK/linux" checkout -q FETCH_HEAD
fi
test "$(git -C "$WORK/linux" rev-parse HEAD)" = "$KERNEL_REV"

cp "$HERE/portenta-x8-kernel.config" "$WORK/linux/.config"
make -s -C "$WORK/linux" "${MAKEARGS[@]}" olddefconfig
make -s -C "$WORK/linux" "${MAKEARGS[@]}" -j"$(nproc)" modules_prepare

rm -rf "$WORK/mod"
mkdir -p "$WORK/mod"
cp "$SRC"/*.c "$SRC"/*.h "$SRC"/Makefile "$WORK/mod/"
make -C "$WORK/linux" "${MAKEARGS[@]}" M="$WORK/mod" W=1 \
	KBUILD_MODPOST_WARN=1 modules 2>&1 | tee "$WORK/build.log"

n=$(ls "$WORK"/mod/*.ko | wc -l)
w=$(grep -c 'warning:' "$WORK/build.log" || true)
echo "modules built: $n of 9, compiler warnings: $w"
[ "$n" -eq 9 ] && [ "$w" -eq 0 ]
