#!/bin/sh
# Read the coprocessor's own counters over the debug port. RUNS ON THE BOARD.
#
# SPDX-License-Identifier: MIT
#
# WHY THIS EXISTS. When the link is silent there are five different reasons
# and five different repairs: the core never started, it faulted, the
# slave-select interrupt never fires, the arming fails, or exchanges happen
# and come up short. The firmware already counts each of those, so the
# distinction is a memory read rather than a reflash - and a flash cycle spent
# to find out which one it is answers nothing that this script does not.
#
# NOTHING IS WRITTEN. Only `mdw`, plus the halt that attaching requires.
#
# THE CORE IS HALTED WHILE THIS RUNS and resumed at the end. That is
# acceptable for this firmware because the application processor is the bus
# master: a halted slave misses exchanges, which shows up as the master's own
# timeouts and nothing worse. Do not reach for this pattern on a core that is
# driving something that must not stop.
#
# The counter addresses come from the built image's symbol table and are
# passed in, because a hardcoded address silently reads the wrong word after
# any change to a static. Produce them with:
#
#   arm-zephyr-eabi-nm -S zephyr.elf | grep -E ' (xchg|arm_failures|bus_stats)$'
set -u

XCHG=${XCHG:-0x24000f3c}
ARMFAIL=${ARMFAIL:-0x24000f20}
BUSSTATS=${BUSSTATS:-0x24000f24}

# SPI3's base, from the device tree the firmware is built from - node
# `spi@40003c00`, nodelabel `spi3`. The first version of this script used
# 0x40003800, which is SPI2 on this family: an unused peripheral whose
# registers read as zeros, reported as though they were the bus being brought
# up. Take the number from `zephyr.dts`, not from memory.
SPI=${SPI:-0x40003c00}
CFG=/tmp/x8m7probe.cfg

: > "$CFG"
# The application processor bit-bangs the debug port on its own pins. These
# are the vendor's numbers from their own programming script: clock 15,
# data 8, reset 10, on the controller at 0x30200000.
printf '%s\n' 'adapter driver imx_gpio' >> "$CFG"
printf '%s\n' 'imx_gpio_peripheral_base 0x30200000' >> "$CFG"
printf '%s\n' 'imx_gpio_speed_coeffs 500000 50' >> "$CFG"
printf '%s\n' 'imx_gpio_swd_nums 15 8' >> "$CFG"
printf '%s\n' 'imx_gpio_srst_num 10' >> "$CFG"
printf '%s\n' 'reset_config srst_only srst_push_pull' >> "$CFG"
printf '%s\n' 'transport select swd' >> "$CFG"
printf '%s\n' 'source [find target/stm32h7x_dual_bank.cfg]' >> "$CFG"
printf '%s\n' 'init' >> "$CFG"

echo "addresses read (override with XCHG= ARMFAIL= BUSSTATS=)"
echo "  xchg         $XCHG   active, ready, then exchanges/short/overruns at +4"
echo "  arm_failures $ARMFAIL"
echo "  bus_stats    $BUSSTATS"
echo

timeout 180 openocd -f "$CFG" \
  -c 'echo "--- is the core running at all ---"' \
  -c 'halt' \
  -c 'echo "--- program counter and stack, read twice to see motion ---"' \
  -c 'reg pc' \
  -c 'reg sp' \
  -c 'resume' \
  -c 'sleep 300' \
  -c 'halt' \
  -c 'reg pc' \
  -c 'echo "--- xchg: active ready pad, exchanges, short_exchanges, overruns ---"' \
  -c "mdw $XCHG 4" \
  -c 'echo "--- arm_failures ---"' \
  -c "mdw $ARMFAIL 1" \
  -c 'echo "--- bus_stats, six words ---"' \
  -c "mdw $BUSSTATS 6" \
  -c 'echo "--- SPI3: CR1 CR2 CFG1 CFG2 IER SR IFCR, in that register order ---"' \
  -c "mdw $SPI 7" \
  -c 'resume' \
  -c 'exit' 2>&1 | grep -E '^---|^0x|^pc |^sp |Error|error|halted|xPSR' | sed 's/^/  /'

echo
echo "SPI3 register map, so the words above can be read without counting"
echo "  +0x00 CR1   bit0 SPE enabled, bit9 CSTART released"
echo "  +0x04 CR2   TSIZE in bits 15:0 - how many bytes this transfer is for"
echo "  +0x08 CFG1  bits 4:0 DSIZE, bits 6:5 FTHLV, bit 15 TXDMAEN, 14 RXDMAEN"
echo "  +0x0c CFG2  bit 22 MASTER (clear means peripheral), 26:24 SSM/SSOE etc"
echo "  +0x10 IER"
echo "  +0x14 SR    CTSIZE in bits 31:16 - bytes STILL OUTSTANDING"
echo "  +0x18 IFCR"
echo
echo "  CR1 = 0 and CFG1 = 0 together mean the peripheral was never configured."
echo "  TSIZE set with CTSIZE equal to it means armed and never clocked."
echo "  CTSIZE between 0 and TSIZE means a transfer stopped part way."

echo
echo "how to read this"
echo "  exchanges 0 and arm_failures 0   nothing ever armed, or no edge arrived"
echo "  exchanges 0 and arm_failures > 0 the arming itself is failing"
echo "  short_exchanges climbing          edges arrive, the length disagrees"
echo "  pc unchanged across the resume    the core is stuck, not running"
