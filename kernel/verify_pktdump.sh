#!/bin/bash
# Is the x8h7 debug packet dump COMPILED INTO the built modules?
#
# SPDX-License-Identifier: MIT
#
# WHY THIS IS THE ONLY CHECK THAT COUNTS. The modules build identically
# whether or not `-DDEBUG` reached the compiler. If it did not, the dump is
# preprocessed away, the modules load, everything looks correct, and the SPI
# link is debugged with no visibility at all - which is the single reason this
# kernel was built. "bitbake succeeded" cannot distinguish the two.
#
# THREE MISTAKES THIS VERSION FIXES, each of which produced a wrong verdict:
#
#  1. It looked in the recipe's work directory. `INHERIT += "rm_work"` DELETES
#     that as soon as the recipe succeeds, so it found nothing and announced
#     "pkt_dump was preprocessed away" - a confident negative from absent
#     evidence, which is a false clean wearing the other hat. It now reads the
#     DEPLOYED PACKAGES, which survive rm_work.
#
#  2. It inspected whichever module came first, which was `x8h7_ui.ko` - a
#     thin character-device wrapper that never had a packet dump in it. The
#     dump belongs to the core driver. It now inspects EVERY module and names
#     each one.
#
#  3. `grep -c` prints `0` AND exits nonzero when there are no matches, so
#     `$(grep -c ... || echo 0)` printed "0\n0" and broke the arithmetic that
#     followed. Counting is done with a function that cannot do that.

set -uo pipefail

WORK="${WORK:-$HOME/lmp}"
LOG="$WORK/buildlogs/stage3.log"
IPKDIR="$WORK/build/deploy/ipk"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# Count matching lines without grep's nonzero-exit-on-zero-matches trap.
countmatch() {
	local n
	n=$(grep -ciE "$1" 2>/dev/null) || n=0
	printf '%s' "${n:-0}"
}

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ)"

echo "--- build result"
printf '  ERROR lines: %s\n' "$(grep -c '^ERROR' "$LOG" 2>/dev/null || true)"
grep -E '^NOTE: Tasks Summary' "$LOG" 2>/dev/null | tail -1 | sed 's/^/  /'

echo
echo "--- what the recipe passed to make (necessary, not sufficient)"
grep -E '^EXTRA_OEMAKE=' "$LOG" 2>/dev/null | cut -c1-200 | sed 's/^/  /'

echo
echo "--- is dynamic debug available in this kernel?"
CFG=$(find "$WORK/build/tmp-lmp_base/work" -path '*linux-lmp*' -name '.config' \
	2>/dev/null | head -1)
if [ -n "$CFG" ]; then
	grep -E '^CONFIG_DYNAMIC_DEBUG|^# CONFIG_DYNAMIC_DEBUG' "$CFG" \
		2>/dev/null | sed 's/^/  /' | head -3
else
	echo "  kernel .config not found"
fi

echo
echo "--- unpacking every x8h7 module package"
PKGS=$(find "$IPKDIR" -name '*x8h7*.ipk' 2>/dev/null | sort)
if [ -z "$PKGS" ]; then
	echo "  none found under $IPKDIR"
	echo
	echo "  VERDICT: CANNOT DETERMINE - nothing to inspect."
	exit 2
fi

mkdir -p "$TMP/all"
for p in $PKGS; do
	d="$TMP/all/$(basename "$p" .ipk)"
	mkdir -p "$d"
	( cd "$d" && ar x "$p" 2>/dev/null && tar xf data.tar* 2>/dev/null )
done

KOS=$(find "$TMP/all" -name '*.ko' 2>/dev/null | sort)
if [ -z "$KOS" ]; then
	echo "  packages hold no .ko"
	echo
	echo "  VERDICT: CANNOT DETERMINE - no module binaries."
	exit 2
fi

echo
echo "--- every module, and what debug material is in it"
any_dump=0
any_dyndbg=0
while IFS= read -r ko; do
	[ -n "$ko" ] || continue
	name=$(basename "$ko")
	size=$(stat -c %s "$ko")
	dumpsym=$(nm "$ko" 2>/dev/null | countmatch 'dump')
	dyn=$(objdump -h "$ko" 2>/dev/null | countmatch '__dyndbg')
	dbgstr=$(strings "$ko" 2>/dev/null | countmatch 'dump|hdr|pkt .*len|rx |tx ')
	printf '  %-22s %7s B   dump-syms=%s  __dyndbg=%s  dbg-strings=%s\n' \
		"$name" "$size" "$dumpsym" "$dyn" "$dbgstr"
	if [ "$dumpsym" -gt 0 ]; then
		any_dump=1
		nm "$ko" 2>/dev/null | grep -iE 'dump' | head -3 | sed 's/^/        /'
	fi
	[ "$dyn" -gt 0 ] && any_dyndbg=1
done <<< "$KOS"

echo
echo "--- the core driver specifically, since the dump lives there"
DRV=$(printf '%s\n' "$KOS" | grep -E 'x8h7_drv\.ko' | head -1)
if [ -z "$DRV" ]; then
	echo "  x8h7_drv.ko NOT among the packaged modules"
	echo
	echo "  VERDICT: CANNOT DETERMINE for the core driver."
	exit 2
fi
echo "  $DRV"
strings "$DRV" 2>/dev/null | grep -iE 'dump|hdr|len=|rx |tx ' | head -10 \
	| sed 's/^/      /'

echo
if [ "$any_dump" -eq 1 ]; then
	echo "  VERDICT: a dump symbol is present - debug output is compiled in"
elif [ "$any_dyndbg" -eq 1 ]; then
	echo "  VERDICT: dynamic-debug call sites are registered; enable at"
	echo "           runtime with /sys/kernel/debug/dynamic_debug/control"
else
	echo "  VERDICT: no dump symbol and no __dyndbg - treat the dump as OFF"
	echo "           and read the x8h7 source for how it is guarded."
fi
