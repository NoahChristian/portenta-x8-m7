#!/bin/sh
# SPDX-License-Identifier: MIT
#
# The C selftests of tests/linkframe, built with the host's own compiler and
# run under the undefined-behavior and address sanitizers. Same sources and
# the same main.c as the emulated run; only printk is supplied by a shim.
#
#   sh tests/native/run.sh [build directory]
#
# A pass is exit 0 with "RESULT pass" in the output. Any sanitizer report
# stops the run with a nonzero exit, and so does any compiler warning.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=${1:-${TMPDIR:-/tmp}/x8-native}
mkdir -p "$out"
cc=${CC:-cc}

src="$root/tests/linkframe/src/main.c"
for f in linkframe linkframe_selftest linkstatus linkstatus_selftest \
	 linkverb linkverb_selftest whoami_core whoami_app whoami_app_selftest \
	 acq acq_synth acq_selftest x8h7 x8h7_selftest x8h7_phase \
	 x8h7_phase_selftest x8h7_xchg x8h7_hunt_selftest; do
	src="$src $root/shared/$f.c"
done
src="$src $root/m7/src/coreclock_plan.c $root/m7/src/coreclock_plan_selftest.c"

# shellcheck disable=SC2086
$cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
	-fsanitize=undefined,address -fno-sanitize-recover=all \
	-fno-omit-frame-pointer \
	-DWHOAMI_APP_TOKEN='"portenta-x8-m4"' \
	-I "$here/shim" -I "$root/shared" -I "$root/m7/src" \
	-o "$out/selftest" $src

"$out/selftest" > "$out/selftest.log" 2>&1 || {
	tail -40 "$out/selftest.log"
	echo "native selftest: the program failed"
	exit 1
}
grep -E 'failures|first failing|RESULT' "$out/selftest.log"
grep -q '^RESULT pass$' "$out/selftest.log" || {
	echo "native selftest: no RESULT pass line"
	exit 1
}
