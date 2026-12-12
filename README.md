# Portenta X8 - M7 Interface — a compute-on-every-core acquisition platform

- **You need:** an Arduino Portenta X8 and Python on your computer. The
  firmware answers the vendor's stock Linux image through the vendor's own
  driver. This project's Linux image, with its own dual-licensed driver and
  faster link, needs Ubuntu 22.04 to build, natively or under the Windows
  Subsystem for Linux (WSL2). The host tests need only Python.
- **You get:** MIT-licensed firmware for both STM32 cores that still gives
  Linux its analog inputs, pulse-width modulation outputs, controller area
  network ports, serial port, clock and general-purpose pins, plus signed
  flashing that reverts by itself if the new image fails. The board checks
  each image against a key pinned on it before writing. And a link between
  the two processors that streams at high bandwidth in both directions at
  once, which the stock Arduino code does not offer.
- **Start at:** `QUICKSTART.md`. Its first path needs no board.

## What this is

The Portenta X8 carries two processors and seven programmable cores, and ships
in a configuration that uses one of them for application code.

An NXP i.MX 8M Mini runs Linux on four Cortex-A53 cores and has a Cortex-M4 of
its own. An STMicroelectronics STM32H747 sits beside it with a Cortex-M7 and a
Cortex-M4. In the stock arrangement the M7 runs Arduino's bridge firmware,
whose job is to present the STM32's peripherals to Linux as kernel devices;
user sketches go on the slower M4; and the i.MX's own M4 is not wired up at
all. So the fastest microcontroller unit (MCU) core on the STM32 forwards
messages, and the application runs on the slowest.

This repository builds the inverse split:

| Core | Stock role | Role here |
|---|---|---|
| 4 x Cortex-A53, Linux | everything | aggregate, store, report, own both MCU flashes |
| STM32 Cortex-M7 | peripheral bridge | acquisition and signal processing, and the bridge |
| STM32 Cortex-M4 | user sketch | hard real time |
| i.MX Cortex-M4 | unused | available: `tools/imxm4/` starts it from Linux; no role yet |

**The link between the processors streams.** The serial peripheral
interface (SPI) between the i.MX and the STM32 moves each exchange by direct
memory access (DMA) at both ends, and every exchange carries data in both
directions at once. Its length is set at run time, anywhere from 256 to
65536 bytes, and a check field covers the whole exchange. So one exchange
can carry a large block of samples to Linux while a request travels the
other way, and a stream, once started, runs continuously with no request
from Linux for each block. The stock Arduino code offers none of this: its
driver sends fixed 256-byte exchanges of 8-bit words, with no check field,
and carries no stream. The two converters streamed together reach more than
2 megabytes a second of samples to Linux; `STATUS.md` has the measured
rates.

**It is a template.** The transport, identity, dispatch and
coordinated-reflash layers are the product. A later project clones this and
drops a tenant into the acquisition seam, or onto the fast path beside it;
`docs/TENANT.md` is the one-page guide, and its first section says what to
change before the first flash.

**Only what is worth sending crosses the link.** Versions are held together
by a `whoami` handshake, and because Linux owns the flash of both STM32 cores
over serial wire debug (SWD), a version mismatch is repaired rather than
merely refused.

The demonstration tenant streams the onboard analog-to-digital converters
(ADCs) to Linux, two of them together at the link's ceiling.

## What it costs

**Linux keeps the bridged peripherals.** The M7 runs this project's own Zephyr
firmware, and it answers the identifiers the vendor's firmware answered, so
Linux registers the same devices: the analog inputs, pulse-width modulation
(PWM) outputs, both controller area network (CAN) controllers, the serial
port, the real-time clock and the general-purpose input/output (GPIO)
expander. The Linux side is this project's own modules, `kernel/x8h7_host/`.
What has been exercised on each, and what has not, is `STATUS.md`.

**The M7 image stays MIT.** Forking the vendor's firmware would have put the
whole M7 image under that firmware's license, the GNU General Public License
(GPL) version 3. The handlers here are this project's own code, written
against the wire format the vendor's Linux modules define. That is not
clean-room; `docs/PROVENANCE.md` sets out what was read.

What it does cost:

- **The Arduino sketch on the STM32's M4.** Both STM32 cores run this
  project's firmware, so there is no Mbed sketch. The M4 is reached through
  the M7 instead: byte-pipe requests `0x80`-`0xBF` are routed to it.
- **A peripheral read shares the link with acquisition.** It waits for the
  exchange in progress to finish.
- **The two-converter stream owns ADC1 and ADC2 while it runs.** Linux reads
  of A0 to A4 are refused for that time; A5 to A7 still answer.
- **Expander pin 28 cannot raise an interrupt.** Its interrupt line is the
  one the link uses to see each exchange begin. The pin still works as an
  input and an output.
- **A PWM capture stops that output, and is refused beside a running
  sibling** on the same timer, because measuring would stop that output too.
- **Resetting the coprocessor takes every bridged device down with it**, and
  flashing the M7 resets it. Linux's devices stop answering until the link
  comes back.

## Where the rest is

To get started you need only `QUICKSTART.md`. Everything under `docs/` is the
evidence and the reasoning. None of it is required reading.

| File | What it holds |
|---|---|
| `QUICKSTART.md` | host tests, flashing a released image, and the full build |
| `STATUS.md` | what is done and what is not, one row per claim, with figures |
| `docs/ARCHITECTURE.md` | one page: what runs where, and the layers data crosses |
| `docs/TENANT.md` | one page: making it yours, and adding a tenant |
| `docs/README.md` | the index of every document and tool |
| `docs/MEASURED.md` | every measurement, dated, with the command that produced it |
| `docs/LICENSING.md` | where the license boundary falls |

## License

MIT, except `kernel/spi-imx/` (GPL-2.0-or-later), patches to the Linux
kernel's serial peripheral controller driver. The host's bridge modules in
`kernel/x8h7_host/` are this project's own, MIT in source, and declare
themselves dual MIT/GPL to the kernel so they may use its GPL-only
functions. See `docs/LICENSING.md`.
