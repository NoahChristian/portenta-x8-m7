#!/bin/bash
# Build m4spin.bin for the i.MX 8M Mini's Cortex-M4 and imxm4ctl for Linux.
# Needs the Zephyr SDK's Arm compiler and Ubuntu's aarch64-linux-gnu-gcc.
set -eu
cd "$(dirname "$0")"
SDK=${ZEPHYR_SDK_INSTALL_DIR:-$HOME/zephyr-sdk-1.0.1}
TC=$SDK/gnu/arm-zephyr-eabi/bin/arm-zephyr-eabi
OUT=${OUT:-build}
mkdir -p "$OUT"
$TC-gcc -mcpu=cortex-m4 -mthumb -O2 -Wall -nostdlib -ffreestanding \
	-T m4spin.ld -o "$OUT/m4spin.elf" m4spin.c
$TC-objcopy -O binary "$OUT/m4spin.elf" "$OUT/m4spin.bin"
$TC-gcc -mcpu=cortex-m4 -mthumb -O2 -Wall -nostdlib -ffreestanding \
	-T m4spin.ld -o "$OUT/m4probe.elf" m4probe.c
$TC-objcopy -O binary "$OUT/m4probe.elf" "$OUT/m4probe.bin"
aarch64-linux-gnu-gcc -O2 -Wall -static -o "$OUT/imxm4ctl" imxm4ctl.c
stat -c '%s bytes %n' "$OUT/m4spin.bin" "$OUT/m4probe.bin" "$OUT/imxm4ctl"
sha256sum "$OUT/m4spin.bin" "$OUT/m4probe.bin"
