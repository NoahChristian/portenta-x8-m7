#!/bin/sh
# Read or set the coprocessor's calendar through the debug port. Runs ON the
# board; copy it across and run it as root.
#
# SPDX-License-Identifier: MIT
#
#   x8rtc_swd_board.sh           read the registers
#   x8rtc_swd_board.sh set       set the calendar from this board's own clock
#
# WHY THIS EXISTS: IT IS THE ONLY WAY THAT WORKS. The bridge's own set path
# does not take. Measured 2026-11-29 - a correct request goes out on the wire
# (`SET_DATE`, 0x01, with {sec, min, hour, mday, mon, year, wday} all in
# range, confirmed byte for byte with the driver's packet dump), the firmware
# source that handles it is correct, and the calendar does not change. Two
# distinct values were sent and neither landed.
#
# WHAT THE REGISTERS SAID, which is what sends this through the debug port
# instead. Before any of this the calendar held 2000-01-15 and advanced one
# second per second, and:
#
#   ISR bit 4  INITS   CLEAR - the calendar had never been initialized
#   BDCR       LSEON 1, LSERDY 1, RTCSEL = LSE, RTCEN 1
#   PWR_CR1    DBP 1  - the backup domain is writable
#   PRER       0x007f00ff - the values the firmware configures
#
# So everything a set needs was already in place and no set had ever landed.
# Writing the registers from here works first time, INITS sets, and the bridge
# then reports the value faithfully - which proves the hardware, the driver
# and the wire format are all willing, and puts the fault in the firmware's
# own set path.
#
# WHAT THIS IS NOT. It does not fix the firmware, so `hwclock -w` still will
# not take. It is a way to put the right time into the part.
#
# WHAT IT COSTS: nothing persistent. No flash is written, the firmware keeps
# running, and the calendar is in the backup domain, so the value survives a
# reboot and a coprocessor reset. Verified across both.
#
# ABOUT A SECOND OR TWO OF ERROR is expected and is the debug port's latency:
# the time is read before the sequence starts and lands a moment later. For a
# calendar that is what matters; for anything tighter this is the wrong
# instrument.
#
# THE SEQUENCE is from the reference manual, not recalled:
#   WPR  <- 0xCA then 0x53     disable register write protection
#   ISR  <- set INIT (bit 7)   stop the calendar and allow writes
#   wait for INITF (bit 6)     printed below, so a failure to enter is visible
#   TR, DR <- the new value    packed decimal, each field converted separately
#   ISR  <- clear INIT         restart it
#   WPR  <- 0xFF               protect the registers again
set -u

RTC=0x58004000
TRA=0x58004000
DRA=0x58004004
ISRA=0x5800400c
WPRA=0x58004024
CFG=/tmp/x8rtc_swd.cfg

mkcfg() {
  : > "$CFG"
  # The application processor bit-bangs the debug port on its own pins. These
  # are the vendor's numbers from their own programming script, not guesses:
  # clock 15, data 8, reset 10, on the controller at 0x30200000.
  printf '%s\n' 'adapter driver imx_gpio' >> "$CFG"
  printf '%s\n' 'imx_gpio_peripheral_base 0x30200000' >> "$CFG"
  printf '%s\n' 'imx_gpio_speed_coeffs 500000 50' >> "$CFG"
  printf '%s\n' 'imx_gpio_swd_nums 15 8' >> "$CFG"
  printf '%s\n' 'imx_gpio_srst_num 10' >> "$CFG"
  printf '%s\n' 'reset_config srst_only srst_push_pull' >> "$CFG"
  printf '%s\n' 'transport select swd' >> "$CFG"
  printf '%s\n' 'source [find target/stm32h7x_dual_bank.cfg]' >> "$CFG"
  printf '%s\n' 'init' >> "$CFG"
}

decode() {
  echo "  TR  hours bits 22:16, minutes 14:8, seconds 6:0, all packed decimal"
  echo "  DR  year 23:16, weekday 15:13, month 12:8, date 5:0"
  echo "  ISR bit 4 INITS set means the calendar has been initialized"
}

mkcfg

if [ "${1:-read}" = "set" ]; then
  # Each field converted on its own. A whole number converted in one step
  # carries a decimal digit into the next field's bits, which produces a
  # plausible wrong date rather than an error.
  bcd() { printf '%d%d' $(( $1 / 10 )) $(( $1 % 10 )); }
  Y=$((10#$(date -u +%y))); MO=$((10#$(date -u +%m))); D=$((10#$(date -u +%d)))
  H=$((10#$(date -u +%H))); MI=$((10#$(date -u +%M))); S=$((10#$(date -u +%S)))
  WD=$(date -u +%u)

  TRV=$(( (0x$(bcd $H) << 16) | (0x$(bcd $MI) << 8) | 0x$(bcd $S) ))
  DRV=$(( (0x$(bcd $Y) << 16) | ($WD << 13) | (0x$(bcd $MO) << 8) | 0x$(bcd $D) ))

  printf 'setting 20%02d-%02d-%02d %02d:%02d:%02d, weekday %s\n' \
    "$Y" "$MO" "$D" "$H" "$MI" "$S" "$WD"
  printf '  TR 0x%08x   DR 0x%08x\n' "$TRV" "$DRV"

  timeout 180 openocd -f "$CFG" \
    -c 'echo "--- before: TR DR CR ISR ---"' \
    -c "mdw $RTC 4" \
    -c "mww $WPRA 0xCA" \
    -c "mww $WPRA 0x53" \
    -c "mww $ISRA 0xFFFFFFBF" \
    -c 'sleep 200' \
    -c 'echo "--- ISR in init mode, bit 6 INITF must be set ---"' \
    -c "mdw $ISRA 1" \
    -c "mww $TRA $TRV" \
    -c "mww $DRA $DRV" \
    -c "mww $ISRA 0xFFFFFF7F" \
    -c 'sleep 200' \
    -c 'echo "--- after: TR DR CR ISR ---"' \
    -c "mdw $RTC 4" \
    -c "mww $WPRA 0xFF" \
    -c 'exit' 2>&1 | grep -E '^0x|^---' | sed 's/^/  /'
else
  timeout 180 openocd -f "$CFG" \
    -c 'echo "--- TR DR CR ISR PRER ---"' \
    -c "mdw $RTC 5" \
    -c 'echo "--- backup domain control ---"' \
    -c 'mdw 0x58024470 1' \
    -c 'echo "--- power control 1 ---"' \
    -c 'mdw 0x58024800 1' \
    -c 'exit' 2>&1 | grep -E '^0x|^---' | sed 's/^/  /'
fi

rm -f "$CFG"

echo
echo "== what the bridge reports, which should now agree =="
printf '  coprocessor clock: %s %s\n' \
  "$(cat /sys/class/rtc/rtc1/date 2>&1)" "$(cat /sys/class/rtc/rtc1/time 2>&1)"
printf '  system clock:      %s\n' "$(date -u '+%Y-%m-%d %H:%M:%S')"

echo
echo "== and the link still works, since the debug port was in use =="
printf '  firmware version: %s\n' "$(cat /sys/kernel/x8h7_firmware/version 2>&1)"
printf '  analog read:      %s\n' \
  "$(cat /sys/bus/iio/devices/iio:device0/in_voltage0_raw 2>&1)"

echo
decode
