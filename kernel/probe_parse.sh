#!/bin/bash
# Find out what `bitbake -e` actually does for the chosen kernel.
#
# SPDX-License-Identifier: MIT
#
# Written to a file and run by path because five separate inline diagnostics
# in this project have been silently rewritten by the outer shell before the
# inner one saw them - including one that reported bitbake absent while
# bitbake was running fine.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
OUT="$WORK/buildlogs/probe.log"
KERNEL=linux-lmp-fslc-imx-xeno4

mkdir -p "$WORK/buildlogs"
cd "$WORK"

{
	echo "=== sourcing the environment"
	# LmP's setup-environment-internal reads $ZSH_VERSION with no default, which
	# is fatal under `set -u`. Disable it across the source only.
	set +u
	MACHINE=portenta-x8 DISTRO=lmp-base . ./setup-environment build
	set -u
	echo "setup-environment returned $?"
	echo "BUILDDIR is now [${BUILDDIR:-unset}]"
	echo "bitbake resolves to [$(command -v bitbake || true)]"
	echo
	echo "=== bitbake -e $KERNEL, first 15 lines and exit status"
	bitbake -e "$KERNEL" > /tmp/be.txt 2>/tmp/be.err
	echo "exit status $?"
	echo "stdout lines: $(wc -l < /tmp/be.txt)"
	echo "stderr lines: $(wc -l < /tmp/be.err)"
	echo "--- stderr"
	head -25 /tmp/be.err
	echo "--- the variables that matter"
	grep -E '^(MACHINE|DISTRO|ACCEPT_FSL_EULA|LINUX_VERSION|KERNEL_BRANCH|LINUX_KERNEL_TYPE)=' /tmp/be.txt
	grep -E '^PREFERRED_PROVIDER_virtual/kernel=' /tmp/be.txt
} > "$OUT" 2>&1

echo "wrote $OUT"
tail -45 "$OUT"
