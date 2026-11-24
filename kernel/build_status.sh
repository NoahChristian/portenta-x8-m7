#!/bin/bash
# Report what the running build is doing. Read-only; safe at any time.
#
# SPDX-License-Identifier: MIT
#
# A script rather than a command line because command substitution does not
# survive the trip through the outer shell here - it has produced both syntax
# errors and, worse, confidently empty answers.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
LOG="$WORK/buildlogs/stage2.log"

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ)"

if pgrep -f bitbake > /dev/null 2>&1; then
	echo "bitbake: RUNNING"
else
	echo "bitbake: not running"
fi

echo
echo "--- compilers resident now, and what memory is left"
printf '  cc1plus/clang processes: %s\n' "$(pgrep -c -f 'cc1plus|clang-14|clang-tblgen' 2>/dev/null || echo 0)"
free -g | awk 'NR==1{print "  "$0} NR==2{print "  "$0}'

echo
echo "--- errors so far"
printf '  ERROR lines: %s\n' "$(grep -c '^ERROR' "$LOG" 2>/dev/null || echo 0)"

echo
echo "--- most recent tasks started"
grep "Running task" "$LOG" 2>/dev/null | tail -3 | sed 's/^/  /' | cut -c1-160

echo
echo "--- did clang-native get past do_compile?"
if grep -q "clang-native.*do_compile: Failed" "$LOG" 2>/dev/null; then
	echo "  NO - it failed again"
elif grep -qE "clang-native.*do_(install|populate_sysroot)" "$LOG" 2>/dev/null; then
	echo "  YES - it is past compiling and into install/sysroot"
elif grep -q "clang_git.bb:do_compile" "$LOG" 2>/dev/null; then
	echo "  still compiling"
else
	echo "  not reached yet in this run"
fi

echo
echo "--- the kernel artifact, which is what stage 2 is for"
ls -la "$WORK"/build/tmp-lmp_base/deploy/images/portenta-x8/*Image* 2>/dev/null \
	| sed 's/^/  /' | head -3 || echo "  not produced yet"
