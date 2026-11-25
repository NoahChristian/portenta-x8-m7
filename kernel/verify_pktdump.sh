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

# THE SYMBOL'S SIZE, BECAUSE ITS PRESENCE DECIDES NOTHING. The driver defines
# pkt_dump twice - a real implementation and an empty stub - on the two sides
# of `#if defined(DEBUG)`. So the symbol is exported either way, and this
# script used to answer "a dump symbol is present - debug output is compiled
# in" for a build whose dump had been preprocessed to a stub. The runbook had
# recorded size as the discriminator since before this script was written;
# the script tested presence anyway. Measured on this bench: the real one is
# 0x178 bytes, the stub 0x018.
#
# Prints the size in bytes, or nothing when nm reports no size for it.
dump_bytes() {
	local hex
	hex=$(nm -S "$1" 2>/dev/null \
		| awk '$NF == "pkt_dump" && NF == 4 { print $2; exit }')
	[ -n "$hex" ] || return 0
	printf '%s' "$((16#$hex))"
}

# Well clear of every measured value, so a legitimate change in the real
# implementation's length does not move the verdict. Measured: the real dump
# 0x178 (376), this driver's stub 0x018 (24), and an empty function with the
# same signature compiled at -O2 just 5. The size is printed either way, so a
# later reader can re-decide rather than trust this number.
STUB_MAX=64


# The verdict for a measured size, kept apart from the measuring so the stub
# branch can be exercised at all. Producing a package whose dump is really
# stubbed means a second kernel build, so without this the refusal path would
# ship having never run, and a mistake in it would surface as a board session
# spent reading a link that dumps nothing. Run `verify_pktdump.sh --selftest`.
verdict_for() {
	local b="${1:-}"
	if [ -z "$b" ]; then
		echo "  VERDICT: CANNOT DETERMINE - a dump symbol is present but nm"
		echo "           reports no size for it, so the real implementation"
		echo "           and the stub cannot be told apart. Check the flags."
		return 2
	fi
	if [ "$b" -gt "$STUB_MAX" ]; then
		printf '  pkt_dump in the core driver is %s bytes (0x%x)\n' "$b" "$b"
		echo "  VERDICT: the REAL dump is compiled in - the link is observable"
		return 0
	fi
	printf '  pkt_dump in the core driver is only %s bytes (0x%x)\n' "$b" "$b"
	echo "  VERDICT: that is the EMPTY STUB. The symbol exists and does"
	echo "           nothing, so the modules will load and dump no packets."
	echo "           -DDEBUG did not reach the compiler; rebuild before"
	echo "           spending a board session on an unobservable link."
	return 1
}


selftest() {
	# (size, expected exit). The stub and no-size cases exist only to show
	# the refusal still happens.
	set -- "376:0" "24:1" "5:1" "65:0" "64:1" ":2"
	fails=0
	for case in "$@"; do
		size=${case%:*}
		want=${case#*:}
		verdict_for "$size" >/dev/null
		got=$?
		if [ "$got" != "$want" ]; then
			printf 'selftest FAIL: size %s expected exit %s, got %s\n' \
				"${size:-<none>}" "$want" "$got" >&2
			fails=$((fails + 1))
		fi
	done
	printf '# 6 case(s), %s failure(s); 4 exist only to show it still refuses\n' \
		"$fails"
	printf '# RESULT %s\n' "$([ "$fails" -eq 0 ] && echo pass || echo FAIL)"
	[ "$fails" -eq 0 ]
}


if [ "${1:-}" = "--selftest" ]; then
	selftest
	exit $?
fi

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
	dumpb=$(dump_bytes "$ko")
	printf '  %-22s %7s B   dump-syms=%s  pkt_dump=%s  __dyndbg=%s  dbg-strings=%s\n' \
		"$name" "$size" "$dumpsym" "${dumpb:-none}" "$dyn" "$dbgstr"
	if [ "$dumpsym" -gt 0 ]; then
		any_dump=1
		nm -S "$ko" 2>/dev/null | grep -iE 'dump' | head -3 | sed 's/^/        /'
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
DRVB=$(dump_bytes "$DRV")
if [ -n "$DRVB" ] || [ "$any_dump" -eq 1 ]; then
	verdict_for "$DRVB"
	exit $?
elif [ "$any_dyndbg" -eq 1 ]; then
	echo "  VERDICT: dynamic-debug call sites are registered; enable at"
	echo "           runtime with /sys/kernel/debug/dynamic_debug/control"
else
	echo "  VERDICT: no dump symbol and no __dyndbg - treat the dump as OFF"
	echo "           and read the x8h7 source for how it is guarded."
fi
