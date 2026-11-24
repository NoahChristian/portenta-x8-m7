#!/bin/bash
# Summarize why a build stage failed. Usage: why_stage_failed.sh [stage]
#
# SPDX-License-Identifier: MIT
#
# WHY NOT JUST grep ERROR. Every compile line in a BitBake log is a full
# command line hundreds of characters long, so `grep -B2 -A18 ERROR` prints
# megabytes - it did once in this project, for one failure. This prints the
# ERROR lines themselves, then the failing task's own log with the command
# echoes stripped.
#
# Note LmP's TMPDIR is `tmp-lmp_base`, and DEPLOY_DIR is `build/deploy`
# OUTSIDE it. Both have already caused a confident wrong answer here.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
STAGE="${1:-4}"
LOG="$WORK/buildlogs/stage${STAGE}.log"

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ)  stage $STAGE"

if [ ! -f "$LOG" ]; then
	echo "no log at $LOG"
	exit 2
fi

echo "--- ERROR lines (the message, not the context)"
grep '^ERROR' "$LOG" | cut -c1-240 | sed 's/^/  /' | head -20

echo
echo "--- task summary"
grep -E '^(NOTE: Tasks Summary|Summary:)' "$LOG" | tail -6 | sed 's/^/  /'

echo
echo "--- the failing task's own log, if ERROR named one"
TASKLOG=$(grep -oE '/[^ ]*/log\.do_[a-z_]+\.[0-9]+' "$LOG" | tail -1)
if [ -n "$TASKLOG" ] && [ -f "$TASKLOG" ]; then
	echo "  $TASKLOG"
	echo "  --- diagnostics, command echoes stripped:"
	grep -vE '^\| \[[0-9]+/[0-9]+\]' "$TASKLOG" \
		| grep -nE "error:|Error|fatal|FAILED|No space|Killed|cannot|not found|Permission|missing" \
		| cut -c1-200 | head -15 | sed 's/^/    /'
	echo "  --- last 12 lines:"
	tail -12 "$TASKLOG" | cut -c1-200 | sed 's/^/    /'
else
	echo "  no task log path in the ERROR lines; last 25 log lines:"
	tail -25 "$LOG" | cut -c1-200 | sed 's/^/    /'
fi

echo
echo "--- disk, since image assembly needs a lot of it"
df -h "$WORK" | tail -1 | sed 's/^/  /'
