#!/bin/sh
# Ask the coprocessor who it is, and record what the bus did. Runs ON the board.
#
# SPDX-License-Identifier: MIT
#
# WHY A SCRIPT AND NOT A COMMAND LINE. Reaching this through the debug bridge
# means a shell inside a shell inside `sudo -S`, and the quoting does not
# survive it: three attempts at the same test returned no output at all while
# the board sat there healthy. Written to a file and run by path, there is no
# nesting to mangle.
#
# WHY IT DETACHES AND WRITES TO A FILE. A write to the byte pipe against a
# coprocessor that is not answering blocks uninterruptibly - signals and
# `timeout` do not touch it - and it takes the calling shell with it. Detached
# with the answer in a file, the test survives the bridge session dying.
#
# Run as root. Reads results from /tmp/linktest.out.

set -u

STATS=/sys/class/spi_master/spi2/statistics
OUT=/tmp/linktest.out
RELAY=/home/fio/x8relay_board.py

# whoami: sync a5 5a, type 0x83, len 2, verb 0x01, sequence 0x01, then the
# check field. Built by tools/linkframe.py on the host, which is the tested
# encoder - this script does not compute frames.
FRAME=${1:-a55a83020101548f}
WINDOW=${2:-8.0}

rm -f "$OUT"

{
	echo "when            $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	echo "frame           $FRAME"
	echo "transfers_before $(cat $STATS/transfers)"
	echo "bytes_before    $(cat $STATS/bytes)"
	echo "errors_before   $(cat $STATS/errors)"
} >> "$OUT"

REPLY=$(python3 "$RELAY" "$FRAME" "$WINDOW" 2>&1)
RC=$?

{
	echo "relay_rc        $RC"
	echo "reply           $REPLY"
	echo "transfers_after $(cat $STATS/transfers)"
	echo "bytes_after     $(cat $STATS/bytes)"
	echo "errors_after    $(cat $STATS/errors)"
	echo "DONE"
} >> "$OUT"
