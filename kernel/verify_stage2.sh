#!/bin/bash
# Verify what stage 2 actually produced. Exit status 0 is a claim; this looks
# for the artifact and reads what is inside it.
#
# SPDX-License-Identifier: MIT
#
# WHAT THIS IS GUARDING AGAINST. A build can succeed and still deliver the
# wrong thing: the stock kernel rather than the real-time one, a real-time
# kernel with the real-time core switched off, or an image left over from an
# earlier run whose timestamp nobody checked. Each is checked separately
# below, because a single "built OK" line distinguishes none of them.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
LOG="$WORK/buildlogs/stage2.log"
# DEPLOY_DIR is build/deploy, OUTSIDE TMPDIR - not where a Yocto reader
# expects it. Guessing the path once produced a confident "deploy directory
# does not exist" while the image was sitting there.
DEPLOY="$WORK/build/deploy/images/portenta-x8"

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ)"

echo "--- errors and the task summary"
printf '  ERROR lines: %s\n' "$(grep -c '^ERROR' "$LOG" 2>/dev/null)"
grep -E '^NOTE: Tasks Summary' "$LOG" 2>/dev/null | tail -1 | sed 's/^/  /'

echo
echo "--- which kernel recipe was built, and its version"
grep -oE 'linux-lmp-fslc-imx-(xeno4|rt)?[a-z-]*-[0-9][^ ]*' "$LOG" 2>/dev/null \
	| sort -u | head -5 | sed 's/^/  /'

echo
echo "--- the deployed kernel image"
if [ -d "$DEPLOY" ]; then
	ls -la "$DEPLOY" 2>/dev/null | grep -iE 'image|zimage|dtb|modules' \
		| head -12 | sed 's/^/  /'
else
	echo "  deploy directory does not exist: $DEPLOY"
fi

echo
echo "--- the built kernel configuration: is the real-time core actually on?"
CFG=$(find "$WORK/build/tmp-lmp_base/work" -path '*linux-lmp*' -name '.config' \
	2>/dev/null | head -1)
if [ -n "$CFG" ]; then
	echo "  config: $CFG"
	for opt in CONFIG_EVL CONFIG_DOVETAIL CONFIG_IRQ_PIPELINE \
		   CONFIG_PREEMPT_RT CONFIG_PREEMPT CONFIG_HIGH_RES_TIMERS \
		   CONFIG_MODULE_SIG_FORCE CONFIG_DEBUG_INFO; do
		printf '    %-28s %s\n' "$opt" \
			"$(grep -E "^${opt}=|^# ${opt} is not set" "$CFG" 2>/dev/null \
			   | head -1 || echo 'absent')"
	done
else
	echo "  no kernel .config found - cannot confirm what was enabled"
fi

echo
echo "--- the kernel source version that was compiled"
VER=$(find "$WORK/build/tmp-lmp_base/work" -path '*linux-lmp*' \
	-name 'include' -prune -o -name 'Makefile' -maxdepth 6 -print 2>/dev/null \
	| head -1)
if [ -n "$VER" ]; then
	awk '/^VERSION|^PATCHLEVEL|^SUBLEVEL|^EXTRAVERSION/ {print "    "$0}' \
		"$VER" 2>/dev/null | head -4
fi
