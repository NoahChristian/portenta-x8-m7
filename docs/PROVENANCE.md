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
| Arduino's Linux kernel modules, the `x8h7` family | **GPL-2.0-or-later** | read for protocol constants and the far end's limits; see below |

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

## The one GPL-sourced item, stated plainly

**`SPI_NSS_SOFT` versus hardware slave-select.** `SPI_NSS_SOFT` is ST's own
constant and the behavior is in ST's reference manual; what Arduino's firmware
supplied was *which* of ST's documented options this board's controller needs.
That is a configuration value for a given topology - one enum - not expression.

It was also independently confirmed on hardware here rather than taken on
trust: with hardware slave-select the peripheral counted 24 slave-select edges
and never shifted a frame in either direction, which is recorded in
`docs/MEASURED.md` with the register dumps.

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
| the strict bound the enqueue path applies to a declared payload | `tools/linktable_board.py`, so the harness asks for what the far end will accept - the host side, not the firmware |
| that subframes are demultiplexed by one hook table on a single link, with no per-peripheral signaling | `docs/PROTOCOL.md` |
| that the request interrupt is edge-triggered in the running system whatever the device tree declares | the request line's handling, confirmed against `/proc/interrupts` |
| that the identity peripheral's receive hook keeps one packet slot and filters no opcode | the reasoning for putting the transport's own channel on `0x0B` |

**What was not taken:** no control flow was transcribed, no data structure was
copied, no comment was carried across, and nothing was pasted. The two sides
are not structurally alike in any case - one is a Linux platform driver, the
other a register-level peripheral on the far end of the wire.

**The modules themselves are not in this repository.** `tdir/` is ignored by
`.gitignore` and holds no tracked file, and this project's own changes to
those modules live in `kernel/x8h7/` under GPL-2.0-or-later with their own
`LICENSE`. The firmware links against none of it: the two run on different
processors and communicate over a wire protocol, with no shared address space
and no combined binary.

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
