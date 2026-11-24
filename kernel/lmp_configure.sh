#!/bin/bash
# Check the host honestly, then create and configure the build directory.
# Runs in WSL2, needs no root.
#
# SPDX-License-Identifier: MIT
#
# THE DEPENDENCY CHECK IS WRITTEN OUT LONGHAND ON PURPOSE. An earlier attempt
# looped over a list with the tool name in a shell variable, run through
# `wsl.exe ... bash -lc '...'` from another shell. The outer shell expanded the
# variable before WSL ever saw it, so the loop tested `command -v` with an
# empty argument - which succeeds - and reported eleven tools present when
# three were missing. A check that cannot fail is not a check, and that is the
# third time this project has been caught by one.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
BUILD="${BUILD:-$WORK/build}"

echo "=== host tools"
missing=0
for tool in git python3 gcc g++ make chrpath diffstat gawk wget cpio unzip \
	    rsync bzip2 xz zstd lz4 file socat texinfo; do
	if command -v "$tool" > /dev/null 2>&1; then
		printf '  %-10s present\n' "$tool"
	else
		printf '  %-10s MISSING\n' "$tool"
		missing=$((missing + 1))
	fi
done
echo "  --> $missing missing"
if [ "$missing" -gt 0 ]; then
	echo
	echo "Install them first (needs a password):"
	echo "    ~/lmp/lmp_setup.sh"
	echo "Stopping here rather than letting bitbake fail halfway."
	exit 1
fi

echo
echo "=== creating the build directory"
cd "$WORK"
# LmP's own script writes conf/local.conf and conf/bblayers.conf and then
# drops into the environment. It is sourced, not run.
set +u
MACHINE="${MACHINE:-portenta-x8}" DISTRO="${DISTRO:-lmp-base}" \
	. ./setup-environment "$(basename "$BUILD")" || {
		echo "setup-environment failed"; exit 1; }
set -u

echo
echo "=== conf/local.conf, as generated"
grep -vE '^\s*#|^\s*$' conf/local.conf | head -20

echo
echo "=== conf/bblayers.conf, as generated"
grep -vE '^\s*#|^\s*$' conf/bblayers.conf

echo
echo "BUILD DIR READY at $PWD"
echo "Nothing has been compiled and no license has been accepted yet."
