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
