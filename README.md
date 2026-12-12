# Portenta X8 - M7 Interface — a compute-on-every-core acquisition platform

- **You need:** an Arduino Portenta X8 and Python on your computer. The
  firmware answers the vendor's stock Linux image through the vendor's own
  driver (proved on stock version 1007). This project's Linux image, with its
  own dual-licensed driver and faster link, needs Ubuntu 22.04 to build,
  natively or under the Windows Subsystem for Linux (WSL2). The host tests
  need only Python.
- **You get:** MIT-licensed firmware for both STM32 cores that still gives
  Linux its analog inputs, pulse-width modulation outputs, controller area
  network ports, serial port, clock and general-purpose pins, plus signed
  flashing that reverts by itself if the new image fails. The board checks
  each image against a key pinned on it before writing. That binds every
  flash made through the loader to that key; root on the board can still
  write the coprocessor directly.
- **Start at:** `QUICKSTART.md`. Its first path needs no board.

## The problem this exists to solve

The Portenta X8 carries two processors and seven programmable cores, and ships
in a configuration that uses one of them for application code.

An NXP i.MX 8M Mini runs Linux on four Cortex-A53 cores and has a Cortex-M4 of
its own. An STMicroelectronics STM32H747 sits beside it with a 480 MHz
Cortex-M7 and a 240 MHz Cortex-M4. In the stock arrangement the M7 runs
Arduino's bridge firmware, whose job is to present the STM32's peripherals to
Linux as kernel devices; user sketches go on the slower M4; and the i.MX's own
M4 is not wired up at all.

So the fastest microcontroller unit (MCU) core on the STM32, the M7, forwards
messages, and the application runs on the slowest, the M4.

This repository builds the inverse split:

| Core | Stock role | Role here |
|---|---|---|
| 4 x Cortex-A53, Linux | everything | aggregate, store, report, own both MCU flashes |
| Cortex-M7, 480 MHz | peripheral bridge | acquisition and signal processing |
| Cortex-M4, 240 MHz | user sketch | hard real time |
| i.MX Cortex-M4, 24 to 400 MHz | unused | **available, no role yet** — runs from Linux at every clock measured, 24 to 400 MHz |

**The i.MX's own M4 is available.** The shipped kernel can drive it, but the
device tree does not describe it, so Linux leaves its clock off and the core
in reset. `tools/imxm4/` starts it anyway, from Linux through `/dev/mem`: it
enables the clock, loads a program into the core's tightly coupled memory
(TCM) and releases reset. The core's own cycle counter, read from Linux,
measured each clock it was set to within 60 parts per million (ppm). Most
sources are outputs of the chip's system phase-locked loop (PLL) circuits:

| Clock source | Divider | Set | Measured |
|---|---:|---:|---:|
| 24 MHz crystal oscillator | 1 | 24 MHz | 24.001 MHz |
| system PLL 2, 200 MHz output | 2 | 100 MHz | 100.006 MHz |
| system PLL 2, 200 MHz output (Linux's setting) | 1 | 200 MHz | 200.011 MHz |
| system PLL 1, 266 MHz output | 1 | 266.7 MHz | 266.682 MHz |
| system PLL 3, 750 MHz | 2 | 375 MHz | 375.021 MHz |
| system PLL 1, 800 MHz output | 2 | 400 MHz | 400.023 MHz |

Any of these sources divided by 1 to 8 is a valid
speed up to 400 MHz, the part's rating. Three further sources exist, but Linux
keeps them switched off. The M4 has no task in this project yet. Method and
the full list of speeds: `docs/MEASURED.md`, "the i.MX's own Cortex-M4 runs".

**Only what is worth sending crosses the link.** Versions are held together by
a `whoami` handshake, and because Linux owns the flash of both STM32 cores over
serial wire debug (SWD), a version mismatch is repaired rather than merely
refused.

**It is a template taken to proof of concept.** The transport, identity,
dispatch and coordinated-reflash layers are the product. Later projects clone
this and drop a tenant into the acquisition seam, or onto the fast path beside
it; `docs/TENANT.md` is the one-page guide.

The demonstration tenant is a high-resolution streaming acquisition platform: a
24-bit simultaneous-sampling converter on the M7, streaming continuously, with
the reduction boundary placed where measurement says it belongs rather than
where it was guessed. It is an exemplar for using both STM32 cores to full
capacity while keeping the i.MX's full peripheral set and Linux.

## What it costs

**Linux keeps the bridged peripherals, since firmware 0.2.0.** In the stock
arrangement the M7 answers the inter-chip link on behalf of the STM32's
peripherals, and Linux sees each one as an ordinary kernel device. Here the M7
runs this project's own Zephyr firmware, and it answers the same identifiers,
so Linux registers the same devices. The Linux side is this project's own MIT
modules, `kernel/x8h7_host/`, which replaced the vendor's in 2026-12:

| Identifier | Device | Checked on the board | Not exercised yet |
|---|---|---|---|
| `0x01` | eight analog-to-digital converter (ADC) inputs | eight readings; A0 to A7 streamed for 10 s with nothing lost; A0 and A5 each driven 0 to 3.0 V, each read on its own input only, linear at 21153 and 21132 counts per volt with offsets under 1.1 mV, so full scale is 3.10 V on both converters | the other six inputs against a source |
| `0x02` | ten pulse-width modulation (PWM) outputs | all ten registered; PWM3 captured on PWM5 through a jumper, exact at three signals and four core clocks, capture included | the other eight outputs on a pin |
| `0x03`, `0x04` | both controller area network (CAN) controllers, FDCAN1 and FDCAN2 | `can1`, on the carrier's transceiver, exchanged frames both ways at 500 kbit/s with a second node: 20 of 20 sent, and a CANopen reply received | `can0`, which has no transceiver on this carrier; either one during a core clock trial |
| `0x05` | the serial port `/dev/ttyX0`, a universal asynchronous receiver/transmitter (UART) | transmit jumpered to receive: a single 20,000-byte write at 115200 and a 50,000-byte write at 921600 come back whole, at the line rate at 115200; hardware flow control, with request to send wired to clear to send: holding clear to send off stops transmit (0 bytes in 3 s mid-stream), and releasing it delivers every held byte in order; request to send deasserting when the coprocessor leaves a byte unread (core halted), with no overrun | - |
| `0x06` | the real-time clock (RTC) | counting; alarms 3 to 20 s ahead reach Linux within the second | its rate to 1 ppm (one 300 s run read -21 ppm, +/- 43); waking a suspended application processor |
| `0x07` | the 34-pin general-purpose input/output (GPIO) expander | all 34 lines registered; two pins jumpered: levels 20 of 20 both ways, and 20 of 20 edges reaching Linux as interrupts | the other 32 lines on a pin |

The third column is what was measured, each with its figures in
`docs/MEASURED.md`. Two of those results need this project's modules and fail
with the vendor's as shipped: the serial port's whole writes and the clock
alarm. `tools/linkgaps.py` lists each open item with the exercise that would close
it. Beside these, `0x09` is the coprocessor describing itself, `0x0A` the byte
pipe the application protocol rides in, and `0x0B` the transport describing
itself; the table of identifiers is `docs/PROTOCOL.md`'s, from
`shared/x8h7.h`.

**The M7 bridges and computes at once, and its image stays MIT.** Forking the
vendor's firmware would have given the same split, with that firmware's
license, the GNU General Public License (GPL) version 3, governing the whole M7
image. The handlers here are this project's own code, written against the wire
format the vendor's Linux modules define. That is not clean-room;
`docs/PROVENANCE.md` sets out what was read.

What it does cost:

- **The Arduino sketch on the STM32's M4.** Both STM32 cores run this
  project's firmware, so there is no Mbed sketch, and nothing on the M7 for one
  to call. The M4 is reached through the M7 instead: byte-pipe requests
  `0x80`-`0xBF` are routed to it, and it answers `whoami` with its own report.
- **A peripheral read shares the link with acquisition.** It waits for the
  exchange in progress to finish, and one 65536-byte exchange takes 21 ms to
  clock at 25 MHz.
- **The two-converter stream owns ADC1 and ADC2 while it runs.** Linux reads
  of A0 to A4 are refused for that time; A5 to A7 still answer.
- **Expander pin 28 cannot raise an interrupt.** It is PD15, and its
  interrupt line is line 15, which the link uses to see each exchange begin on
  PA15. The pin still works as an input and an output.
- **A PWM capture stops that output, and is refused beside a running
  sibling.** Capture measures a signal applied to the output's pin, so the
  output does not drive while it measures. It is refused, as a timeout on the
  host, when another output on the same timer is running, because measuring
  would stop that output and change its period.
- **Resetting the coprocessor takes every bridged device down with it**, and
  flashing the M7 resets it. Linux's devices stop answering until the link
  comes back.

## Where the rest is

To get started you need only `QUICKSTART.md`. Everything under `docs/` is the
evidence behind the claims in this README and in `STATUS.md`: the measurements,
the designs and the reasoning. None of it is required reading.

| File | What it holds |
|---|---|
| `QUICKSTART.md` | host tests, flashing a released image, and the full build |
| `docs/ARCHITECTURE.md` | one page: what runs where, and the layers data crosses |
| `docs/TENANT.md` | one page: adding a tenant, including the fast path |
| `STATUS.md` | what is done and what is not, one row per claim |
| `docs/README.md` | why Zephyr, how the pieces fit, changing the exchange length, and the index of every document and tool |
| `docs/MEASURED.md` | every measurement, dated, with the command that produced it |
| `docs/measured/` | the tables and logs the sweep tools write |
| `docs/LICENSING.md` | where the license boundary falls |

## License

MIT, except `kernel/spi-imx/` (GPL-2.0-or-later), patches to the Linux
kernel's serial peripheral controller driver. The host's bridge modules in
`kernel/x8h7_host/` are this project's own, MIT in source, and declare
themselves dual MIT/GPL to the kernel so they may use its GPL-only
functions. See `docs/LICENSING.md`.
