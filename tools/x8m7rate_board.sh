#!/bin/sh
# What fraction of the controller's transfers does the coprocessor complete?
# RUNS ON THE BOARD.
#
# SPDX-License-Identifier: MIT
#
# The transport now completes exchanges, but not all of them, and "some" is not
# a number. This provokes a known count of transfers and reads the
# coprocessor's completion counter either side of them, so the rate is a
# measurement rather than an impression.
#
# BOTH NUMBERS COME FROM A COUNTER, not from an inference. The controller's
# byte total is the kernel's own; the completion total is the firmware's own,
# read over the debug port.
#
# THE DEBUG PORT HALTS THE CORE to read it, which costs a few transfers at
# each end. With twenty provoked transfers that is visible in the result, so
# the provoked count is printed beside the deltas rather than assumed away.
set -u

EOT_ADDR=${EOT_ADDR:-0x24000f28}
N=${N:-20}
CFG=/tmp/x8m7rate.cfg
STATS=/sys/class/spi_master/spi2/statistics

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

read_eot() {
  timeout 120 openocd -f "$CFG" \
    -c 'halt' -c "mdw $EOT_ADDR 1" -c 'resume' -c 'exit' 2>&1 \
    | grep -E "^0x" | awk '{print $2}'
}

echo "== before =="
b_bytes=$(cat "$STATS/bytes" 2>/dev/null || echo 0)
b_eot=$(read_eot)
printf '  controller bytes: %s\n' "$b_bytes"
printf '  completions:      %s (0x%s)\n' "$((0x${b_eot:-0}))" "${b_eot:-0}"

echo
echo "== provoking $N transfers =="
i=0
while [ "$i" -lt "$N" ]; do
  timeout 3 cat /sys/kernel/x8h7_firmware/version >/dev/null 2>&1
  i=$((i + 1))
done
echo "  done"

echo
echo "== after =="
a_bytes=$(cat "$STATS/bytes" 2>/dev/null || echo 0)
a_eot=$(read_eot)
printf '  controller bytes: %s\n' "$a_bytes"
printf '  completions:      %s (0x%s)\n' "$((0x${a_eot:-0}))" "${a_eot:-0}"

echo
echo "== the rate =="
d_bytes=$((a_bytes - b_bytes))
d_xfer=$((d_bytes / 256))
d_eot=$(( $((0x${a_eot:-0})) - $((0x${b_eot:-0})) ))
printf '  controller transfers: %s\n' "$d_xfer"
printf '  coprocessor completions: %s\n' "$d_eot"
if [ "$d_xfer" -gt 0 ]; then
  printf '  completed: %s%%\n' "$((d_eot * 100 / d_xfer))"
else
  echo "  the controller did not transfer - nothing to rate"
fi
