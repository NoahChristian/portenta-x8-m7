#!/bin/bash
# Stop a running BitBake cleanly. Completed tasks survive in sstate, so this
# costs only whatever task was in flight.
#
# SPDX-License-Identifier: MIT
#
# A script rather than a command line because command substitution and loop
# syntax do not survive the trip through the outer shell - `$(seq 1 20)` came
# back as a syntax error. Every inline attempt in this project has failed the
# same way.

set -uo pipefail

if ! pgrep -f bitbake > /dev/null 2>&1; then
	echo "bitbake is not running"
	exit 0
fi

echo "asking bitbake to stop"
pkill -TERM -f bitbake

waited=0
while [ "$waited" -lt 40 ]; do
	if ! pgrep -f bitbake > /dev/null 2>&1; then
		echo "stopped cleanly after ${waited}s"
		exit 0
	fi
	sleep 2
	waited=$((waited + 2))
done

echo "did not stop in ${waited}s, forcing"
pkill -KILL -f bitbake
sleep 2

if pgrep -f bitbake > /dev/null 2>&1; then
	echo "STILL RUNNING - something is wrong, do not start another build"
	exit 1
fi

echo "stopped"
