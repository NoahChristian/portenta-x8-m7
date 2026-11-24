#!/bin/bash
# Extract ONLY the compiler diagnostic from a failed task log.
#
# SPDX-License-Identifier: MIT
#
# Reading the build log directly is a mistake: every compile line in it is a
# full command line hundreds of characters long, so grepping for "error" with
# context prints megabytes. This filters out the command echoes first.
#
# Also note LmP sets TMPDIR to `tmp-lmp_base`, not `tmp`, which is why a
# find rooted at build/tmp/work finds nothing.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
TMPD="${TMPD:-$WORK/build/tmp-lmp_base}"
PATTERN="${1:-clang-native}"

LOG=$(find "$TMPD/work" -path "*${PATTERN}*" -name "log.do_compile*" \
	2>/dev/null | head -1)

if [ -z "$LOG" ]; then
	echo "no compile log under $TMPD/work matching $PATTERN"
	exit 1
fi

echo "log: $LOG"
echo "lines: $(wc -l < "$LOG")"
echo
echo "=== diagnostics, with command echoes stripped"
# Drop lines that are compiler invocations (they contain -o and -c or are
# ninja progress markers), then look for real messages.
grep -vE '^\| \[[0-9]+/[0-9]+\]' "$LOG" \
	| grep -nE "error:|fatal error|internal compiler error|virtual memory exhausted|Killed|out of memory|cannot allocate|No space left|undefined reference|ninja: build stopped" \
	| cut -c1-220 | head -20

echo
echo "=== last 15 non-command lines"
grep -vE '^\| \[[0-9]+/[0-9]+\]' "$LOG" | tail -15 | cut -c1-220
