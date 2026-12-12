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

# The two engine streams serving that bus, and the buffers they move into.
#
# WHICH STREAM IS WHICH, derived rather than assumed: the overlay asks for
# `<&dmamux1 0 62 ...>` for transmit and `<&dmamux1 1 61 ...>` for receive.
# Multiplexer channels 0 to 7 are controller 1's streams 0 to 7, so transmit
# is stream 0 and receive is stream 1. A stream's registers begin at
# base + 0x10 + 0x18 * stream, so stream 0 is at 0x40020010 and stream 1 at
# 0x40020028.
#
# NDTR IS THE NUMBER THAT SETTLES THE QUESTION. It counts items still to
# move, so it says what each engine actually did rather than what it was
# asked to do.
DMATX=${DMATX:-0x40020010}
DMARX=${DMARX:-0x40020028}

# The buffers themselves, from the image's symbol table. Two sets of 256
# bytes each, back to back.
RXBUF=${RXBUF:-0x24000000}
TXBUF=${TXBUF:-0x24000200}

# The two input/output ports carrying this bus. The protocol document and the
# board's pin control put slave-select on PA15 and clock, host-in and host-out
# on PC10, PC11 and PC12.
#
# WHY READ THESE AT ALL. The peripheral can be enabled, armed and released
# while its pins are still plain inputs, and then no clock ever reaches it. In
# that state the slave-select interrupt still fires, because the external
# interrupt controller watches the pin independently of which peripheral owns
# it - so edges get counted while nothing is ever transferred. Mode 2 is
# alternate function, and the function number has to be 6 for this bus.
# The clock controller.
#
# WHY IT IS READ HERE. The shift register runs from a KERNEL clock that is
# separate from the bus clock the registers answer on. A peripheral with its
# bus clock on will accept every configuration write, report them back
# correctly, let an engine fill its queue - and still be unable to move a
# single frame, because nothing is clocking the shifter. Every register then
# reads exactly as configured, so the configuration is read back as proof it
# is correct and the search goes looking for a fault that is not there.
#
# This board points the peripheral's kernel clock at `per_ck`, fed from the
# internal oscillator, because the silicon's own default names a
# phase-locked loop this board does not run.
RCC=${RCC:-0x58024400}

# The external interrupt controller.
#
# WHICH EDGE, SETTLED STATICALLY. The rising-trigger and falling-trigger
# selection registers say exactly which edges a line is armed for, with no
# dependence on when a handler got around to reading a pin. Bit 15 is the
# slave-select line.
#
# A level read inside the handler cannot answer this: by the time the handler
# runs, the controller may have asserted chip select again, so the pin reads
# low after a rising-edge trigger. That measurement was tried and returned
# both answers - 217 low against 119 high - which is what an ambiguous probe
# looks like rather than a both-edges configuration.
EXTI=${EXTI:-0x58000000}

GPIOA=${GPIOA:-0x58020000}
GPIOC=${GPIOC:-0x58020800}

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

echo "addresses read (override with XCHG= ARMFAIL= BUSSTATS= SPI= DMATX= DMARX= RXBUF= TXBUF=)"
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
  -c 'echo "--- TX engine, DMA1 stream 0: CR NDTR PAR M0AR ---"' \
  -c "mdw $DMATX 4" \
  -c 'echo "--- RX engine, DMA1 stream 1: CR NDTR PAR M0AR ---"' \
  -c "mdw $DMARX 4" \
  -c 'echo "--- rx_buf set 0, first 16 bytes: what the controller actually sent ---"' \
  -c "mdb $RXBUF 16" \
  -c 'echo "--- rx_buf set 1, first 16 bytes ---"' \
  -c "mdb $((RXBUF + 256)) 16" \
  -c 'echo "--- tx_buf set 0, first 16 bytes: what we were sending ---"' \
  -c "mdb $TXBUF 16" \
  -c 'echo "--- EXTI RTSR1 then FTSR1: bit 15 is the slave-select line ---"' \
  -c "mdw $EXTI 1" \
  -c "mdw $((EXTI + 4)) 1" \
  -c 'echo "--- RCC CR: bit0 HSION, bit2 HSIRDY ---"' \
  -c "mdw $RCC 1" \
  -c 'echo "--- RCC D1CCIPR: CKPERSEL in bits 29:28, 0 means the internal oscillator ---"' \
  -c "mdw $((RCC + 0x4c)) 1" \
  -c 'echo "--- RCC D2CCIP1R: SPI123SEL in bits 14:12, 4 means per_ck ---"' \
  -c "mdw $((RCC + 0x50)) 1" \
  -c 'echo "--- RCC CFGR: SWS in bits 5:3 is the live system clock source ---"' \
  -c "mdw $((RCC + 0x10)) 1" \
  -c 'echo "--- GPIOA MODER OTYPER OSPEEDR PUPDR IDR: PA15 is slave-select ---"' \
  -c "mdw $GPIOA 5" \
  -c 'echo "--- GPIOA AFRL AFRH: PA15 nibble is AFRH bits 31:28, wants 6 ---"' \
  -c "mdw $((GPIOA + 0x20)) 2" \
  -c 'echo "--- GPIOC MODER OTYPER OSPEEDR PUPDR IDR: PC10 clk PC11 miso PC12 mosi ---"' \
  -c "mdw $GPIOC 5" \
  -c 'echo "--- GPIOC AFRL AFRH: PC10/11/12 nibbles in AFRH, each wants 6 ---"' \
  -c "mdw $((GPIOC + 0x20)) 2" \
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
echo "  eot_n climbing                   the transport is running; this is THE number"
echo "  eot_n flat, nss_edges_n climbing exchanges start and never finish"
echo "  arm_failures > 0                 the arming itself is failing"
echo "  spi_spurious_n > 0               the peripheral interrupted for an error"
echo "  pc unchanged across the resume   every thread is blocked, which is"
echo "                                   correct when no exchange has completed"
echo
echo "  nss_edges_n IS NOT A TRANSFER COUNT. Its interrupt line is shared"
echo "  across six pins, so it over-counts; dividing by it once produced a 4%"
echo "  completion rate where the real rate was 100%. For a rate, use"
echo "  tools/board/x8m7rate_board.sh, which takes its denominator from the"
echo "  application processor's own byte counter."
