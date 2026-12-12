# Where the hardware facts came from

This firmware is MIT. It talks to a bus whose behavior is defined by the
silicon, and the settings that make that bus work are facts about the part
rather than anybody's expression. This file records which fact came from
which document, so the licensing position is auditable from the record
instead of resting on an assertion.

**The rule followed here: the silicon vendor is the authority.** ST makes the
part and publishes both the reference manual and a permissively licensed
driver, so a register-level question goes to ST first.

| source | license | status |
|---|---|---|
| ST reference manual and `stm32h7xx_*.h` field definitions | BSD-3-Clause | preferred |
| ST hardware abstraction and low-level drivers in the Zephyr tree | BSD-3-Clause, `Copyright 2021 STMicroelectronics` | preferred |
| the published inter-chip protocol document | a wire format, not copyrightable | the basis of `shared/x8h7.{c,h}` |
| Arduino's coprocessor firmware, `portentax8-stm32h7-fw` | **GPL-3.0-or-later** | read as a working reference; see below |
| Arduino's Linux kernel modules, the `x8h7` family | **GPL-2.0** (`x8h7_drv.c` alone is marked or-later) | read for protocol constants and the far end's limits; see below |

## Facts taken, and from where

| fact | source | license |
|---|---|---|
| Arm both engines **before** enabling the peripheral; the engine fills the queue the moment it comes up, so nothing needs writing by hand | `HAL_SPI_TransmitReceive_DMA` | BSD-3 |
| `CSTART` is set only for a controller, never a peripheral | the same function's `if (hspi->Init.Mode == SPI_MODE_MASTER)` guard, and `LL_SPI_StartMasterTransfer`'s own description | BSD-3 |
| No hand-written data-register byte is needed anywhere | absence of any such write in ST's driver | BSD-3 |
| Register field positions - `CR2.TSIZE` at 15:0, `SR.CTSIZE` at 31:16, `CFG2.MASTER` at 22, `CFG2.SSM` at 26 | `stm32h747xx.h` | BSD-3 |
| Engine stream register layout, `base + 0x10 + 0x18 * stream`, and that the remaining count is the authoritative measure | ST reference material | BSD-3 |
| **Software slave-select is what this topology needs** | **Arduino's `MX_SPI3_Init`** | **GPL-3.0** |
| Abort and re-arm rather than toggling enable: clear the enable bit, gate BOTH engine request lines closed, clear every status flag, then start each engine and open its own request line | `SPI_AbortTransfer` and `HAL_SPI_TransmitReceive_DMA` | BSD-3 |
| **Completion drives the exchange cycle**, through the end-of-transfer interrupt, rather than a slave-select edge | ST's driver signals a finished transfer through its completion callback and enables the peripheral's interrupt to do it | BSD-3 |
| The end-of-transfer, overrun and underrun interrupt helpers, and the flag-clear helpers | `stm32h7xx_ll_spi.h` | BSD-3 |

## The first GPL-sourced item, stated plainly

It was the only one until 0.2.0 brought back the bridged peripherals; the
facts that work needed are in the next section.

**`SPI_NSS_SOFT` versus hardware slave-select.** `SPI_NSS_SOFT` is ST's own
constant and the behavior is in ST's reference manual; what Arduino's firmware
supplied was *which* of ST's documented options this board's controller needs.
That is a configuration value for a given topology - one enum - not expression.

It was also independently confirmed on hardware here rather than taken on
trust: with hardware slave-select the peripheral counted 24 slave-select edges
and never shifted a frame in either direction, which is recorded in
`docs/MEASURED.md` with the register dumps.

## The bridged peripherals, added to this record 2026-12-08

Firmware 0.2.0 serves identifiers `0x01` to `0x07` again: the analog inputs,
pulse outputs, both controller area network (CAN) controllers, the serial
port, the real-time clock and the pin expander. Every one of them answers a
host module that already exists, so what each needed was two kinds of fact:
**what the host sends and expects back**, which only the host's modules
define, and **which pin of the part each host-side number means**, which is
board wiring.

**From Arduino's GPL-2.0 kernel modules**, the interface each one speaks.
All of it is wire format:

| fact | where it is used |
|---|---|
| per-peripheral opcode values, and each payload's field order, widths and byte order | `m7/src/p_*.c`, one file per peripheral |
| the converter read: one opcode per input, reply in the same opcode with a 16-bit little-endian value | `m7/src/p_adc.c` |
| the pulse-output packet: enable and polarity in the low bits of the first word, the period in the second | `m7/src/p_pwm.c` |
| the CAN bit-timing packet, the filter packet, the frame layout with its extended and remote flags in the top bits of the identifier, and the status packet's two bytes | `m7/src/p_can.c` |
| the serial port's configuration word: data bits, stop bits, parity, flow control, baud | `m7/src/p_uart.c` |
| the clock's date reply as exactly seven bytes, month counted from zero and year from 2000 | `m7/src/p_rtc.c` |
| the pin expander's direction modes, its read reply as exactly two bytes, and its unsolicited interrupt packet | `m7/src/p_gpio.c` |
| how long each host reader waits for its answer | the reason replies leave ahead of the stream in `x8h7_build_outgoing()` |
| that the CAN module computes bit timing against 100 MHz | the second phase-locked loop in the M7 overlay |

**From Arduino's GPL-3.0 coprocessor firmware**, board wiring and start-up
state. Each is a fact about which copper goes where, or what state a host
finds at boot:

| fact | where it is used |
|---|---|
| which pin is analog input 0 to 7 | `m7/src/p_adc.c`, `adcN` pin control in the M7 overlay |
| which pin is pulse output 0 to 9 | `m7/src/p_pwm.c` |
| the order of the 34 pins behind the expander's numbers | `m7/src/p_gpio.c` |
| which pins carry both CAN controllers and the serial port, flow control included | the M7 overlay |
| that the clock runs from the external 32.768 kHz crystal | `m7/src/p_rtc.c` |
| that both CAN controllers accept every frame until the host installs a filter | the default filters in `m7/src/p_can.c` |

**From ST, as before**, everything a pin connects to inside the part: which
converter input, which timer channel and alternate function, which kernel
clock selector, the clock's register sequence, the 127 and 255 prescalers
that divide 32.768 kHz to one hertz, the boot request for the second core.
The pin-control labels in the overlay are ST's own names for these
combinations, from the Zephyr tree.

**What was not taken** is the same as for the modules below: no control flow,
no data structure, no comment, nothing pasted. The vendor firmware serves
these peripherals through ST's hardware abstraction; this one drives the
timers and the clock at register level and the rest through Zephyr's
drivers, so the two are not structurally alike. The vendor firmware was read
from a scratch copy outside this repository, and none of it is tracked.

## The kernel modules, added to this record 2026-12-03

**This file named Arduino's GPL-3.0 firmware and not its GPL-2.0 Linux
modules, and the modules are the work that has been read most.** They are a
separate work under a separate license, so leaving them out left the record
silent about the largest part of what was consulted - which defeats the
purpose of keeping a record at all.

What was taken from them, and all of it is interface fact rather than
expression:

| fact | where it is used |
|---|---|
| the peripheral identifier values, `0x01` through `0x0A` | `shared/x8h7.h`, which already attributes them to the vendor's driver family |
| the opcode values on the identity and byte-pipe peripherals | `shared/x8h7.h` |
| `X8H7_BUF_SIZE` and `X8H7_PKT_SIZE`, and the 248-byte subframe cap they imply | the length arithmetic, and the correction that the cap was 248 rather than 1024 |
| the strict bound the enqueue path applies to a declared payload | `tools/board/linktable_board.py`, so the harness asks for what the far end will accept - the host side, not the firmware |
| that subframes are demultiplexed by one hook table on a single link, with no per-peripheral signaling | `docs/PROTOCOL.md` |
| that the request interrupt is edge-triggered in the running system whatever the device tree declares | the request line's handling, confirmed against `/proc/interrupts` |
| that the identity peripheral's receive hook keeps one packet slot and filters no opcode | the reasoning for putting the transport's own channel on `0x0B` |

**What was not taken:** no control flow was transcribed, no data structure was
copied, no comment was carried across, and nothing was pasted. The two sides
are not structurally alike in any case - one is a Linux platform driver, the
other a register-level peripheral on the far end of the wire.

**The modules themselves are not in this repository.** `tdir/` is ignored by
`.gitignore` and holds no tracked file. This project's 30 patches to those
modules were kept in `kernel/x8h7/` under GPL-2.0 until 2026-12-08, when the
rewrite below replaced them; they survive in the history only.

## The host modules, rewritten, added to this record 2026-12-08

`kernel/x8h7_host/` is nine Linux modules under MIT, replacing Arduino's
GPL-2.0 modules of the same names. **This is not a clean-room rewrite.** Every
session that wrote it had read Arduino's modules and this project's patches to
them, and that is stated here rather than left to be discovered.

What each source was used for:

| source | used for |
|---|---|
| the coprocessor's own handlers, `m7/src/p_*.c`, and `shared/x8h7.h` (MIT, this project's) | the wire: every opcode, payload layout, and which requests are answered |
| this project's 30 patches, `kernel/x8h7/` as it was | behavior only: the fallback state, the check word, back pressure, the counters, and the fixes to stale replies and to remove |
| Arduino's modules at `c0b3550` | interface facts only: compatible strings, driver and device names, device numbers, line and channel counts, sysfs and module parameter names, ioctl numbers, and the reported ADC scale |
| the Linux 6.1 subsystem headers and documentation | every framework call and callback signature |

Each module was written from that brief without Arduino's file open beside it
as a template, and each records the interface facts it took. Arduino's
function breakdown was not followed: the link module, for example, has an
explicit reply-matching interface (`x8h7_reply`, `x8h7_call`) that the vendor
modules do not.

**Measured overlap, and what it is.** Comments removed, every source line of
25 characters or more was compared against Arduino's nine `.c` files and
headers. 124 lines match. All of them are one of:

- a compatible string, a peripheral number or the ioctl magic;
- a signature the kernel framework dictates, such as
  `static int x8h7_pwm_apply(struct pwm_chip *chip, struct pwm_device *pwm,`;
- an operations-table entry `.op = x8h7_<module>_<op>`, whose name follows
  from the module's name and the kernel's name for the operation, and the
  `module_platform_driver` line.

No line of logic matches. The RTC module shares none; the link module, at
1,115 lines, shares five, all framework boilerplate. Against the patched tree
the link module shares 129, because its 46 parameter names, its counters and
its fallback constants are the patches' own, written by this project, and
the parameter names are interface that tools depend on.

**This is not legal advice**, and nobody on this project is a lawyer. What the
record supports is the factual claim: written by this project, from this
project's own protocol, keeping the old modules' interface.

## The honest caveat

**Arduino's GPL-3.0 firmware was read**, as a working reference, while
diagnosing a link that had been dead for days. A clean-room claim is strongest
when the copyleft source has not been read, and that is no longer true here.

What is true, and is what this file exists to show: nothing was copied
verbatim, no control flow was transcribed, and every structural decision has
a BSD-3 source in ST's own driver. Documented provenance is auditable where "I
did not look" is not.

## For future work

Register-level questions go to **ST's reference manual and ST's drivers**,
which are permissive and authoritative for the part. Arduino's firmware is a
useful second opinion on what a working configuration looks like on this
board, and anything taken from it belongs in the table above.
