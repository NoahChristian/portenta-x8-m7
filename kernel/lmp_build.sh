#!/bin/bash
# Build, in stages chosen so the risky parts fail early. Runs in WSL2, no root.
#
# SPDX-License-Identifier: MIT
#
# WHY NOT JUST BUILD THE IMAGE. A full image is hours and tens of gigabytes,
# and almost everything that can go wrong here goes wrong in the first few
# minutes of parsing or in the kernel:
#
#   - three layers added by hand, one of which caps at this Yocto release
#   - a machine that comes from an out-of-tree layer
#   - a license gate that aborts the build when unset
#   - a kernel chosen against the machine default, whose board patches live in
#     a bbappend that matches by recipe NAME and might therefore not apply
#   - a module flag that has to reach a specific recipe
#
# So this runs in stages. Each one is a question worth answering on its own,
# and a failure at stage 1 costs minutes rather than an afternoon.
#
#   stage 1  parse everything and show the configuration bitbake really has
#   fetch    download every source the image needs, before compiling any
#   stage 2  the kernel alone - does the Xenomai variant build for this board
#   stage 3  the x8h7 module alone - and does the debug flag reach it
#   stage 4  the image
#
# WHY A SEPARATE FETCH STAGE, ADDED AFTER IT WAS NEEDED. Each stage above
# fetches only its own target's dependency tree, on demand, so sources arrive
# scattered across hours of building. That cost an afternoon: the Xenomai
# userspace library entered the graph only at stage 4, by which time its
# upstream host was returning 502, and the build had already compiled
# thousands of tasks before finding out. Fetching everything first means a
# dependency on an unreachable server is discovered in minutes, and means the
# rest of the build can run with the network down.
#
# `-k` is the point of it: without that, the first unreachable host hides
# every other one, and the fetch problems get discovered one build at a time
# rather than all at once.
#
# Usage:  lmp_build.sh [stage]      default: all stages in order
#         lmp_build.sh 2            just the kernel
#         lmp_build.sh fetch        just download, compile nothing

set -euo pipefail

WORK="${WORK:-$HOME/lmp}"
BUILDDIR="${BUILDDIR:-$WORK/build}"
IMAGE="${IMAGE:-lmp-base-console-image}"
KERNEL="linux-lmp-fslc-imx-xeno4"
STAGE="${1:-all}"
LOGDIR="$WORK/buildlogs"

mkdir -p "$LOGDIR"
cd "$WORK"

# On Python 3.14 or newer the default multiprocessing start method
# cannot carry BitBake 2.0's parser state - it dies with an unpicklable
# lambda before parsing a single recipe. pyfix/sitecustomize.py puts the
# start method back to the one this BitBake was written for, for this shell
# only. See kernel/pyfix/sitecustomize.py.
export PYTHONPATH="$WORK/pyfix${PYTHONPATH:+:$PYTHONPATH}"

# The environment has to be re-established in every shell; sourcing it is the
# only supported way in and it also re-exports BUILDDIR.
set +u
MACHINE=portenta-x8 DISTRO=lmp-base . ./setup-environment "$(basename "$BUILDDIR")" \
	> /dev/null
set -u

stamp() { date -u +%Y-%m-%dT%H:%M:%SZ; }

run_stage() {
	local n="$1" what="$2"
	shift 2
	local log="$LOGDIR/stage$n.log"
	echo "=== $(stamp) stage $n: $what"
	echo "    log: $log"
	# NOT an `if` around the call: inside an if-condition `set -e` is
	# suspended, and this function previously reported OK for a stage whose
	# every command had failed. The status is captured and tested instead.
	local rc=0
	"$@" > "$log" 2>&1 || rc=$?
	if [ "$rc" -eq 0 ]; then
		echo "=== $(stamp) stage $n OK"
		sed -n "1,25p" "$log"
		return 0
	fi
	echo "=== $(stamp) stage $n FAILED - last 40 lines:"
	tail -40 "$log"
	return 1
}

stage1() {
	# Parsing alone. Proves the layers, the machine and the license gate.
	bitbake -e "$KERNEL" | grep -E \
		'^(MACHINE|DISTRO|ACCEPT_FSL_EULA|PREFERRED_PROVIDER_virtual/kernel|LINUX_VERSION|KERNEL_BRANCH|LINUX_KERNEL_TYPE)=' \
		> "$LOGDIR/stage1-vars.txt"
	cat "$LOGDIR/stage1-vars.txt"
	# And prove the board patches actually reached this recipe, which is the
	# thing a name-matched bbappend could silently fail to do.
	echo "--- board files in this kernel's SRC_URI:"
	bitbake -e "$KERNEL" | sed -n 's/^SRC_URI="\(.*\)"$/\1/p' | tr ' ' '\n' \
		| grep -E 'portenta|x8' || { echo "    NONE - the board append did not apply"; return 1; }
}

stage2() { bitbake "$KERNEL"; }

stage3() {
	bitbake x8h7
	echo "--- did the debug flag reach the module recipe?"
	bitbake -e x8h7 | grep -E '^EXTRA_OEMAKE=' || true
}

stage4() { bitbake "$IMAGE"; }

stagefetch() {
	# Every source for the whole image, and nothing compiled. -k so that one
	# unreachable host reports alongside the others instead of masking them.
	bitbake --runall=fetch -k "$IMAGE"
}

case "$STAGE" in
1) run_stage 1 "parse and show configuration" stage1 ;;
fetch) run_stage fetch "download all sources for $IMAGE" stagefetch ;;
2) run_stage 2 "kernel $KERNEL" stage2 ;;
3) run_stage 3 "x8h7 module" stage3 ;;
4) run_stage 4 "image $IMAGE" stage4 ;;
all)
	run_stage 1 "parse and show configuration" stage1
	run_stage fetch "download all sources for $IMAGE" stagefetch
	run_stage 2 "kernel $KERNEL" stage2
	run_stage 3 "x8h7 module" stage3
	run_stage 4 "image $IMAGE" stage4
	;;
*) echo "unknown stage: $STAGE"; exit 2 ;;
esac

echo
echo "=== $(stamp) done. Artifacts:"
ls -la "$BUILDDIR/deploy/images/portenta-x8/" 2>/dev/null | head -20 || \
	echo "    (no deploy directory yet)"
