# Scope: an MIT-licensed host driver in place of the patched vendor modules

**Done the same day, and kept as the record of the plan.** The scope below was
written on 2026-12-08; the nine modules it describes are
`kernel/x8h7_host/`, and the patch series it replaces has been removed. The
phases were not taken in order: all nine were written together and proved
together on the bench, against `tools/linkpair.py`, `tools/linkcheck.py` and
`tools/linklen.py` (9 of 9 lengths, both directions). What changed for a user
is listed per module in `docs/notes/kernel/x8h7_host.md`.

## Why this exists

Everything in this tree is MIT except two directories of patches to copyleft
Linux kernel code (see `docs/LICENSING.md`):

- `kernel/x8h7/`, 30 patches to Arduino's `x8h7` kernel modules
  (`arduino/portentax8-x8h7` at `c0b3550`). The image build fetches Arduino's
  source and applies them, so the host driver that runs is Arduino's modules
  with this project's changes, and stays under the GNU General Public License
  (GPL) version 2.
- `kernel/spi-imx/`, patches to the kernel's own serial peripheral interface
  (SPI) controller driver, including the direct memory access (DMA) burst
  patch. A change to a file in the Linux kernel is GPL, and no rewrite of
  this project's code changes that. **This scope does not cover it.**

The `x8h7` modules carry the link and present the coprocessor's peripherals
as ordinary Linux devices: a byte pipe, general-purpose input/output (GPIO),
pulse-width modulation (PWM), the real-time clock (RTC), the
analog-to-digital converter (ADC) through the industrial input/output (IIO)
subsystem, a universal asynchronous receiver/transmitter (UART) serial port,
and the controller area network (CAN) bus.

Replacing the `x8h7` modules with this project's own modules is what would
take `kernel/x8h7/` off the GPL side.

## How big it is

Counted by applying all 30 patches to a copy of Arduino's tree at `c0b3550`
and counting each file before and after. **The unit is lines of code:**
non-blank lines left after removing `//` and `/* */` comments. Comments are
not counted because this project's comment density is much higher than the
vendor's, and they would inflate the patched figures. "Ours" is the patched
count less the vendor count, and is a net figure: the series removes 193
lines and adds 3,334 in total, comments included.

| Module | What Linux gets from it | Vendor | Patched | Ours |
|---|---|---|---|---|
| `x8h7_drv` | the link itself: SPI transfers, framing, check field, flow lines, length negotiation, 46 module parameters | 391 | 1,224 | 833 |
| `x8h7_ui` | `/dev/x8h7_ui`, the byte pipe | 150 | 249 | 99 |
| `x8h7_h7` | `/dev/x8h7_h7`, the coprocessor's identity | 331 | 372 | 41 |
| `x8h7_uart` | `/dev/ttyX0` | 429 | 539 | 110 |
| `x8h7_rtc` | `rtc1`, including the alarm patch 0030 enables | 197 | 256 | 59 |
| `x8h7_gpio` | a GPIO chip with an interrupt domain | 528 | 573 | 45 |
| `x8h7_adc` | `iio:device0` | 156 | 176 | 20 |
| `x8h7_pwm` | PWM outputs | 166 | 173 | 7 |
| `x8h7_can` | `can0` and `can1` | 566 | 566 | 0 |
| headers | `x8h7.h`, `x8h7_can.h`, `x8h7_ioctl.h`, `debug.h`, `x8h7-priv.h` | 166 | 176 | 10 |
| **Total** | | **3,080** | **4,304** | **1,224** |

What the table says about the work:

- **About 4,300 lines of code to write, plus comments.** Most of this
  project's own work, 833 lines, is in the core module, which is also the
  part the bench exercises hardest.
- **The CAN module has no line of this project's in it.** It would be written
  from nothing, and `can1` would need its frame exchange repeated on the
  bench before the new module counts as working.
- **The other peripheral modules are mostly vendor code**, and each is an
  ordinary client of one kernel subsystem (tty, RTC, GPIO, IIO, PWM), with
  that subsystem's own documentation to write against.

## The interface it has to keep

Kept as it is, nothing outside `kernel/x8h7/` changes: no tool, no device
tree, no configuration.

- **Device-tree compatible strings**, `portenta,x8h7*`. The overlay that
  names them comes from Arduino's layer, whose metadata is MIT, so it can stay
  as it is.
- **Module names**: `x8h7_drv`, `x8h7_ui` and the rest. The module-loading
  configuration and the blacklist refer to them by name.
- **All 46 parameter names** under `/sys/module/x8h7_drv/parameters/`. The
  tools read `crc_errors`, `crc_checked`, `size_reverts`, `link_hz`,
  `flow_pause`, `ui_rx_dropped`, the `t_*` timers and others by name, and
  `crc_enable` selects the wire format at load time.
- **Device nodes and their commands**: `/dev/x8h7_ui`, `/dev/x8h7_h7`,
  `/dev/ttyX0`, `iio:device0`, `rtc1`, `can0` and `can1`, and the command
  numbers in `x8h7_ioctl.h`.
- **Free to redesign:** the six exported functions the core offers the
  peripheral modules. That interface is internal to the driver, and no tool
  sees it.

## What keeps the result this project's own

- **Write from this project's sources**: the wire format in `shared/x8h7.h`,
  `docs/PROTOCOL.md`, and the kernel's documentation for each subsystem. Copy
  no lines from Arduino's files, and do not carry their structure across.
- **This project's own patch logic can be reused where it stands alone**: the
  counters, the check-field table, flow control and length negotiation. A
  hunk that edits inside one of Arduino's functions has to be written again,
  not lifted, because its context is Arduino's code.
- **It is not clean-room.** Every session that would write it has read
  Arduino's driver, as `docs/PROVENANCE.md` already records. An independent
  rewrite is a reasonable basis for an MIT license; this is not legal advice.
- **Asking Arduino to relicense does not settle it alone**: `x8h7_drv.c` also
  carries copyright notices from 2006 and 2007 held by others.
- **Declare the module license "Dual MIT/GPL"**, so the module may use the
  kernel functions exported only to GPL-compatible modules.

## The order

1. **The core, the byte pipe and the identity node**: about 1,850 lines of
   code. `tools/linkcheck.py` and `tools/linklen.py` must pass before it is
   believed. Arduino's peripheral modules can keep running on the new core in
   the meantime, but the tree is not MIT-only until step 3 is done, because
   their patches stay in `kernel/x8h7/` until then.
2. **UART, RTC, ADC, GPIO and PWM**: about 1,700 lines of code, each checked
   against its item in `tools/linkgaps.py`.
3. **CAN**: about 650 lines of code, then a `can1` frame exchange on the
   bench.

The step estimates are the patched figures above, rounded up for the glue a
standalone module needs. Every step is an image build and a module install on
the Linux side. The coprocessor firmware does not change, so nothing is
flashed to it. Installing modules has oopsed the kernel before, so expect a
restart partway through an install.
