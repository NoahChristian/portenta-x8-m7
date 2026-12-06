#!/bin/sh
# bringup.sh - capture the Portenta X8's stock state. READ-ONLY, BY DESIGN.
#
# Runs ON THE BOARD. Push it with tools/probe.py, which captures the output.
#
# WHY READ-ONLY IS A RULE HERE AND NOT A PREFERENCE. There is exactly one
# chance to record what this board looked like before this project changed
# anything about it, and it is before. So this script opens no character
# device, writes no sysfs entry, loads no module and flashes nothing. In
# particular it does NOT read /dev/x8h7_ui: that read blocks until a packet
# arrives, and a probe that hangs on an idle board is a probe nobody runs.
#
# A MISSING FILE IS INFORMATION, NOT A REASON TO SKIP. Every lookup prints
# either its content or the word ABSENT. Two different states would
# otherwise produce the same empty output - a lookup that found no file, and
# a lookup that never ran - and "the probe printed nothing about remote
# processors" is exactly the ambiguity this is written to avoid.
#
# Exit status is always 0. This script reports; it does not judge.

say() {
	echo ""
	echo "=== $* ==="
}

# Print a file's contents, or say plainly that it is not there.
cat_or_absent() {
	if [ -r "$1" ]; then
		cat "$1" 2>&1
	elif [ -e "$1" ]; then
		echo "PRESENT BUT UNREADABLE: $1"
	else
		echo "ABSENT: $1"
	fi
}

# Print a directory listing, or say plainly that it is not there.
ls_or_absent() {
	if [ -d "$1" ]; then
		ls -1 "$1" 2>&1
		# An empty directory and a populated one are different answers.
		if [ -z "$(ls -A "$1" 2>/dev/null)" ]; then
			echo "(directory exists and is EMPTY)"
		fi
	else
		echo "ABSENT: $1"
	fi
}

# Run a command if it exists, otherwise say which one was missing.
run_or_absent() {
	cmd=$1
	shift
	if command -v "$cmd" >/dev/null 2>&1; then
		"$cmd" "$@" 2>&1
	else
		echo "ABSENT: command '$cmd' is not on this image"
	fi
}

echo "bringup.sh - Portenta X8 stock state"
echo "captured: $(date -u '+%Y-%m-%dT%H:%M:%SZ') UTC"
echo "READ-ONLY: this script changes nothing on the board."

say "identity: kernel and image"
run_or_absent uname -a
cat_or_absent /etc/os-release
cat_or_absent /etc/hostname

say "identity: Foundries.io / LmP target"
cat_or_absent /etc/os-release.d/lmp-ver
cat_or_absent /var/sota/current-target
run_or_absent fioctl --version

say "identity: the STM32 bridge firmware"
# These two are created by the x8h7_h7 kernel module. If they are ABSENT the
# module is not loaded, which is itself the finding.
cat_or_absent /sys/kernel/x8h7_firmware/version
cat_or_absent /sys/kernel/x8h7_firmware/chip_uid

say "the x8h7 kernel modules"
run_or_absent lsmod | grep -i x8h7 || echo "(no x8h7 module in lsmod output)"

say "character devices the x8h7 family creates"
# Listed, never opened. Opening the byte pipe would block.
ls -l /dev/x8h7_ui /dev/x8h7_h7 /dev/ttyX0 2>&1

say "industrial input/output devices (the bridged ADC)"
ls_or_absent /sys/bus/iio/devices
for d in /sys/bus/iio/devices/iio:device*; do
	[ -e "$d/name" ] && echo "$d -> $(cat "$d/name" 2>&1)"
done

say "SPI controllers and the x8h7 slave binding"
ls_or_absent /sys/bus/spi/devices
ls_or_absent /sys/class/spi_master

say "general-purpose input/output controllers"
run_or_absent gpiodetect
ls_or_absent /sys/class/gpio

# -----------------------------------------------------------------------
# THE i.MX CORTEX-M4 QUESTION.
#
# The vendor's board device tree has no remote-processor node, no mailbox and
# no reserved-memory carve-out, and the board kernel fragment says nothing
# about either framework. That establishes "absent from the vendor layer". It
# does NOT establish "unavailable on the shipped image", because the NXP base
# include and the upstream default configuration were never read.
#
# Only the running board can tell those apart. A NEGATIVE RESULT IS A RESULT
# and gets written up in docs/MEASURED.md either way.
# -----------------------------------------------------------------------
say "remote processors: does the i.MX Cortex-M4 exist here?"
ls_or_absent /sys/class/remoteproc
for r in /sys/class/remoteproc/remoteproc*; do
	[ -e "$r/name" ] && echo "$r name=$(cat "$r/name" 2>&1) state=$(cat "$r/state" 2>&1)"
done

say "remote processors: kernel configuration"
if [ -r /proc/config.gz ]; then
	zcat /proc/config.gz 2>/dev/null | grep -iE 'REMOTEPROC|RPMSG|IMX_DSP|MAILBOX' \
		|| echo "(no matching symbols in /proc/config.gz)"
else
	echo "ABSENT: /proc/config.gz"
	cfg="/boot/config-$(uname -r)"
	if [ -r "$cfg" ]; then
		grep -iE 'REMOTEPROC|RPMSG|IMX_DSP|MAILBOX' "$cfg" \
			|| echo "(no matching symbols in $cfg)"
	else
		echo "ABSENT: $cfg"
		echo "NOTE: kernel configuration not exposed on this image."
		echo "      This is NOT evidence either way about remote-processor support."
	fi
fi

say "remote processors: live device tree"
ls_or_absent /proc/device-tree/reserved-memory
run_or_absent find /proc/device-tree -maxdepth 2 -iname '*rproc*' -o -maxdepth 2 -iname '*m4*' -o -maxdepth 2 -iname '*mailbox*'

say "remote processors: kernel log"
run_or_absent dmesg | grep -iE 'remoteproc|rpmsg|imx-rproc' || echo "(nothing in dmesg)"

say "kernel log: the x8h7 link"
run_or_absent dmesg | grep -iE 'x8h7|ecspi' || echo "(nothing in dmesg)"

say "the vendor flashing and module scripts"
ls_or_absent /usr/arduino/extra
ls_or_absent /usr/lib/firmware/arduino/stm32h7-fw

say "services that own the MCU cores"
run_or_absent systemctl list-units --type=service --no-pager --all \
	| grep -iE 'm4|stm32|x8h7|monitor' || echo "(no matching services)"

say "processors and memory"
run_or_absent nproc
grep -E 'model name|Features|processor' /proc/cpuinfo 2>&1 | head -20
run_or_absent free -h

say "done"
echo "Nothing above changed the board."
exit 0
