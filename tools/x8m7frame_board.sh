#!/bin/sh
# Where does an inner frame stop on its way through the coprocessor?
# RUNS ON THE BOARD.
#
# SPDX-License-Identifier: MIT
#
# The byte pipe carries our own frames inside the vendor superframe, so a
# request that gets no answer could have stopped at any of four places. Each
# layer keeps its own counter, so reading all four either side of one write
# says which one it reached:
#
#   bus      superframes, subframes - did the superframe arrive and parse
#   frame    frames, crc_errors, resyncs - did a complete inner frame come out
#   verb     requests, unknown_verb - did dispatch run
#   output   g_out_len - did a reply get queued for the next exchange
#
# And one more, because the four above can all be satisfied while the answer
# never leaves: the completion count, beside the controller's own byte total.
# A reply built into a buffer that is never clocked looks identical from the
# first four counters to a reply that went out and was thrown away.
#
# WHY NOT JUST READ THE DEVICE BACK. The vendor driver's read ignores
# O_NONBLOCK: x8h7_ui_read calls wait_event_interruptible unconditionally, so
# a read with nothing queued does not return and the caller's own timeout
# never runs. This writes and then reads counters instead, which cannot hang.
#
# THE DEBUG PORT HALTS THE CORE to read memory. That costs the link a few
# exchanges at each end, and cannot disturb the counters themselves, which
# only ever increase.
#
# THE ADDRESSES COME FROM THE IMAGE'S OWN SYMBOL TABLE and the field names
# from the struct order, so a field inserted in the firmware without this
# list changing would mislabel the values rather than fail. Pass the
# addresses in when the image is rebuilt.
set -u

RXSTATS=${RXSTATS:-0x24000e58}
BUSSTATS=${BUSSTATS:-0x24000e74}
VERBS=${VERBS:-0x24000e8c}
OUTLEN=${OUTLEN:-0x24000e40}
OUTDROP=${OUTDROP:-0x24000e3c}
EOT=${EOT:-0x24000f30}
STATS=/sys/class/spi_master/spi2/statistics
# A request frame, type 0x83, carrying verb 0x01 (whoami) and sequence 0x01.
# The frame type is the one the verb layer claims; any other type is parsed,
# counted as unknown and dropped, which looks the same from outside as a link
# that never delivered it.
FRAME=${FRAME:-a55a83020101548f}
CFG=/tmp/x8m7frame.cfg
BIN=/tmp/x8m7frame.bin

BUS_NAMES="superframes subframes unknown_periph check_errors malformed oversize"
RX_NAMES="frames unknown_type crc_errors resyncs bad_length timeouts dropped_bytes"
VERB_NAMES="requests replies unknown_verb denied bad_args too_big"

: > "$CFG"
printf '%s\n' 'adapter driver imx_gpio' >> "$CFG"
printf '%s\n' 'imx_gpio_peripheral_base 0x30200000' >> "$CFG"
printf '%s\n' 'imx_gpio_speed_coeffs 500000 50' >> "$CFG"
printf '%s\n' 'imx_gpio_swd_nums 15 8' >> "$CFG"
printf '%s\n' 'imx_gpio_srst_num 10' >> "$CFG"
printf '%s\n' 'reset_config srst_only srst_push_pull' >> "$CFG"
printf '%s\n' 'transport select swd' >> "$CFG"
printf '%s\n' 'source [find target/stm32h7x_dual_bank.cfg]' >> "$CFG"
printf '%s\n' 'init' >> "$CFG"

# One halt per snapshot, so the four layers are read from the same instant.
# Words are printed one per line, in order, with no addresses: the caller
# knows how many belong to each struct.
snapshot() {
  timeout 120 openocd -f "$CFG" \
    -c 'halt' \
    -c "mdw $BUSSTATS 6" \
    -c "mdw $RXSTATS 7" \
    -c "mdw $VERBS 6" \
    -c "mdw $OUTLEN 1" \
    -c "mdw $OUTDROP 1" \
    -c "mdw $EOT 1" \
    -c 'resume' -c 'exit' 2>&1 \
    | grep -E '^0x[0-9a-f]+: ' | sed 's/^[^:]*: *//' | tr ' ' '\n' \
    | grep -E '^[0-9a-f]+$'
}

# Print one struct's worth of words against its field names, taking them from
# the flat word list at a given offset.
show() {
  from=$1; names=$2; words=$3
  i=$from
  for name in $names; do
    w=$(echo "$words" | sed -n "${i}p")
    if [ -z "$w" ]; then
      printf '    %-14s (not read)\n' "$name"
    else
      printf '    %-14s %u\n' "$name" "$((0x$w))"
    fi
    i=$((i + 1))
  done
}

report() {
  words=$1
  n=$(echo "$words" | grep -c .)
  if [ "$n" -ne 22 ]; then
    echo "  READ 22 WORDS EXPECTED, GOT $n - the debug port did not deliver" >&2
    echo "$words" | sed 's/^/    /' >&2
    return 1
  fi
  echo "  bus layer"
  show 1 "$BUS_NAMES" "$words"
  echo "  frame layer"
  show 7 "$RX_NAMES" "$words"
  echo "  verb layer"
  show 14 "$VERB_NAMES" "$words"
  echo "  output queue"
  show 20 "g_out_len g_out_dropped" "$words"
  echo "  transport"
  show 22 "completions" "$words"
  printf '    %-14s %s\n' controller_bytes \
    "$(cat "$STATS/bytes" 2>/dev/null || echo unreadable)"
  return 0
}

echo "== before =="
before=$(snapshot)
report "$before" || exit 1

echo
echo "== writing the frame: $FRAME =="
if [ ! -c /dev/x8h7_ui ]; then
  echo "  /dev/x8h7_ui is not a character device - the driver did not bind" >&2
  exit 2
fi
python3 -c 'import sys, os; os.write(1, bytes.fromhex(sys.argv[1]))' \
  "$FRAME" > "$BIN" || exit 2
# A write goes out synchronously with the next exchange. Bounded, because a
# link that has stopped answering would otherwise hold this open.
if timeout 10 sh -c "cat $BIN > /dev/x8h7_ui"; then
  printf '  wrote %s bytes\n' "$(wc -c < "$BIN")"
else
  echo "  THE WRITE DID NOT RETURN within 10s" >&2
fi

echo
echo "== after =="
after=$(snapshot)
report "$after" || exit 1

# The counters say what this side did. They cannot say whether the answer
# survived the trip back: our own driver patch rejects a superframe whose
# declared length is past what the receive buffer holds, and a rejection is
# recorded there and nowhere else.
echo
echo "== what the application processor made of the reply =="
printf '  frames rejected by the header check: %s\n' \
  "$(dmesg | grep -c 'x8h7.*discard')"
dmesg | grep -iE 'x8h7.*(discard|claims|checksum)' | tail -5 | sed 's/^/    /'
