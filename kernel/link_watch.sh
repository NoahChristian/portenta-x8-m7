#!/bin/bash
# Is the build in LLVM's link phase, and is memory about to run out again?
#
# SPDX-License-Identifier: MIT
#
# WHY THIS IS A SEPARATE CHECK. The compile phase runs many small processes;
# the LINK phase runs few very large ones. Linking LLVM's binaries can take
# several gigabytes each, so the cap that makes compiling safe can still be
# too high for linking - the peak arrives at the end, after hours of apparent
# success.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
LOG="$WORK/buildlogs/stage2.log"
BUILD="$WORK/build/tmp-lmp_base/work/x86_64-linux/clang-native/14.0.6-r0/build"

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ)"

echo "--- memory, in gigabytes"
free -g | awk 'NR<=3{print "  "$0}'

echo
echo "--- linkers running now (ld / lld / lto)"
pgrep -a -f 'ld\.lld|ld\.gold|/ld$|ld\.bfd|collect2|lto1' 2>/dev/null \
	| cut -c1-120 | sed 's/^/  /' | head -8 || echo "  none"

echo
echo "--- compilers running now"
printf '  cc1plus: %s\n' "$(pgrep -c -f cc1plus 2>/dev/null)"

echo
echo "--- the ten largest processes, resident size in megabytes"
ps -eo rss=,comm= --sort=-rss 2>/dev/null | head -10 \
	| awk '{printf "  %8.0f MB  %s\n", $1/1024, $2}'

echo
echo "--- ninja progress, if the build directory reports it"
if [ -f "$LOG" ]; then
	grep -oE '^\| \[[0-9]+/[0-9]+\]' "$LOG" 2>/dev/null | tail -1 \
		| sed 's/^| /  last logged step: /' || echo "  no step markers"
fi

echo
echo "--- linking is near the end: how many .o files exist vs expected"
if [ -d "$BUILD" ]; then
	printf '  object files built: %s\n' \
		"$(find "$BUILD" -name '*.o' 2>/dev/null | wc -l)"
	printf '  binaries/libraries so far: %s\n' \
		"$(find "$BUILD/bin" "$BUILD/lib" -maxdepth 1 -type f 2>/dev/null | wc -l)"
else
	echo "  build directory not present"
fi
