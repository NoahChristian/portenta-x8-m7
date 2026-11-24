#!/bin/bash
# Did this build RESUME the earlier compile, or start it over?
#
# SPDX-License-Identifier: MIT
#
# WHY IT MATTERS. If it resumed, the earlier work counts and the remaining
# time is short. If it started over, every object compiled before the failure
# was thrown away, and the elapsed time means something completely different.
#
# WHY TIMESTAMPS SETTLE IT. The task counter does not: the task graph is
# recomputed each run, so 899 becoming 762 says nothing about the work. But
# an object file older than the relaunch can only have come from the earlier
# run.
#
# THE LIKELY CULPRIT IF IT RESTARTED. `cmake_do_configure` removes the build
# directory before configuring. If do_configure re-ran - which it does when
# the task hash changes - every object went with it.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
LOG="$WORK/buildlogs/stage2.log"
R="$WORK/build/tmp-lmp_base/work/x86_64-linux/clang-native/14.0.6-r0"
B="$R/build"

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ)"

echo "--- when did the work directory and build directory last get recreated"
for d in "$R" "$B"; do
	if [ -d "$d" ]; then
		printf '  %s  %s\n' "$(stat -c %y "$d" | cut -d. -f1)" "$d"
	else
		printf '  MISSING  %s\n' "$d"
	fi
done

echo
echo "--- oldest and newest object file (the actual answer)"
if [ -d "$B" ]; then
	find "$B" -name '*.o' -printf '%T@ %TY-%Tm-%Td %TH:%TM:%TS %p\n' 2>/dev/null \
		| sort -n > /tmp/objtimes.txt
	if [ -s /tmp/objtimes.txt ]; then
		printf '  oldest: %s\n' "$(head -1 /tmp/objtimes.txt | cut -d' ' -f2-3)"
		printf '  newest: %s\n' "$(tail -1 /tmp/objtimes.txt | cut -d' ' -f2-3)"
		printf '  count:  %s\n' "$(wc -l < /tmp/objtimes.txt)"
	else
		echo "  no object files"
	fi
fi

echo
echo "--- ninja keeps its own build history; how many steps has it recorded"
if [ -f "$B/.ninja_log" ]; then
	printf '  .ninja_log entries: %s\n' "$(grep -vc '^#' "$B/.ninja_log" 2>/dev/null)"
	printf '  .ninja_log modified: %s\n' "$(stat -c %y "$B/.ninja_log" | cut -d. -f1)"
else
	echo "  no .ninja_log - ninja has no memory of earlier steps"
fi

echo
echo "--- did do_configure run again this time? that is what wipes the tree"
printf '  do_configure runs logged: %s\n' \
	"$(grep -c 'clang_git.bb:do_configure' "$LOG" 2>/dev/null)"
ls -1 "$R/temp"/log.do_configure.* 2>/dev/null | sed 's/^/  /' | tail -3

echo
echo "--- total steps this compile expects"
grep -oE '\[[0-9]+/[0-9]+\]' "$LOG" 2>/dev/null | tail -1 \
	| sed 's/^/  last step marker in log: /'
