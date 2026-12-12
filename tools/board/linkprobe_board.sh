#!/bin/sh
# Start the coprocessor cleanly, drive one exchange at it, then read its own
# counters. Runs ON the board, as root.
#
# SPDX-License-Identifier: MIT
#
# WHY THE ORDER MATTERS, AND WHY THIS IS A SCRIPT. Attaching the debugger
# RESETS this coprocessor - its own output says `external reset detected` - so
# every naive "run it, then attach and read the counters" check reads a chip
# that restarted microseconds earlier. Three separate readings in this project
# were wasted that way and one of them produced a confident wrong diagnosis.
#
# So the debugger session has to span the whole experiment: reset the core,
# let it settle, drive traffic at it from the other side WHILE it runs, then
# halt and read without ever re-attaching. That needs two things happening at
# once, which a single command line cannot express.
#
# Usage: linkprobe_board.sh [frame-hex]
# Results land in /tmp/linkprobe.out.

set -u

CFG=/usr/arduino/extra/openocd_script-imx_gpio.cfg
# Where tools/x8link.py pushes the relay (RELAY_REMOTE); override with X8_RELAY.
RELAY=${X8_RELAY:-/tmp/x8relay_board.py}
STATS=/sys/class/spi_master/spi2/statistics
OUT=/tmp/linkprobe.out
REPLY=/tmp/linkprobe.reply
FRAME=${1:-a55a83020101548f}

# Both output paths are predictable and /tmp is world-writable, so check what
# is there before writing to either as root - a symlink left at one of these
# names would redirect the write. The names are kept because the documented
# workflow reads them back; see linktest_board.sh for the same guard and the
# same reasoning.
for p in "$OUT" "$REPLY"; do
	if [ -L "$p" ] || { [ -e "$p" ] && [ ! -f "$p" ]; }; then
		echo "refusing to write $p: it already exists and is not a regular file" >&2
		exit 1
	fi
	rm -f -- "$p"
done

# Counter addresses, from `nm zephyr.elf`. These move with every build, so the
# caller passes them in rather than this script guessing.
A_TIMING=${A_TIMING:-0x240008a8}
A_BUSSTATS=${A_BUSSTATS:-0x24000b44}
A_ACQ=${A_ACQ:-0x240004b8}
A_ERRORS=${A_ERRORS:-0x24000b90}

rm -f "$OUT"
echo "when $(date -u +%Y-%m-%dT%H:%M:%SZ)" >> "$OUT"
echo "transfers_before $(cat $STATS/transfers)" >> "$OUT"

# The debugger session: start the core, hold it running for eight seconds,
# then halt once and dump everything.
openocd -f "$CFG" \
	-c init \
	-c "reset run" \
	-c "sleep 8000" \
	-c halt \
	-c "mdw 0x40003c00 6" \
	-c "mdw $A_TIMING 8" \
	-c "mdw $A_BUSSTATS 6" \
	-c "mdw $A_ACQ 1" \
	-c "mdw $A_ERRORS 1" \
	-c resume -c exit >> "$OUT" 2>&1 &
OCD=$!

# Two seconds for the core to boot and arm its first transfer, then one
# exchange driven at it from the Linux side, inside the debugger's window.
sleep 2
( python3 "$RELAY" "$FRAME" 4.0 > "$REPLY" 2>&1; \
  echo "relay_rc $?" >> "$REPLY" ) &

wait $OCD

echo "transfers_after $(cat $STATS/transfers)" >> "$OUT"
echo "--- relay ---" >> "$OUT"
cat "$REPLY" >> "$OUT" 2>/dev/null || echo "(relay still blocked)" >> "$OUT"
echo DONE >> "$OUT"
