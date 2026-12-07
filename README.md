# Portenta X8 - M7 Interface — a compute-on-every-core acquisition platform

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
| i.MX Cortex-M4 | unused | unresolved — see `docs/MEASURED.md` |

**Only what is worth sending crosses the link.** Versions are held together by
a `whoami` handshake, and because Linux owns the flash of both STM32 cores over
serial wire debug (SWD), a version mismatch is repaired rather than merely
refused.

**It is a template taken to proof of concept.** The transport, identity,
dispatch and coordinated-reflash layers are the product. Later projects clone
this and drop a tenant into the acquisition seam.

The demonstration tenant is a high-resolution streaming acquisition platform: a
24-bit simultaneous-sampling converter on the M7, streaming continuously, with
the reduction boundary placed where measurement says it belongs rather than
where it was guessed. It is an exemplar for using both STM32 cores to full
capacity while keeping the i.MX's full peripheral set and Linux.

## What it costs: Linux loses the bridged peripherals

In the stock arrangement the M7 answers the inter-chip link on behalf of the
STM32's peripherals, and Linux sees each one as an ordinary kernel device. Here
the M7 runs this project's own Zephyr firmware, which answers three of the
link's peripheral identifiers and no others. Every bridged device goes:

| Identifier | What Linux no longer has |
|---|---|
| `0x01` | the analog-to-digital converter (ADC) inputs |
| `0x02` | the pulse-width modulation (PWM) outputs |
| `0x03`, `0x04` | both controller area network (CAN) controllers, FDCAN1 and FDCAN2 |
| `0x05` | the serial port, a universal asynchronous receiver/transmitter (UART) |
| `0x06` | the real-time clock (RTC) |
| `0x07` | the general-purpose input/output (GPIO) expander |

A read of any of them returns an error, and that error is the expected result,
not a regression. What still answers is `0x09`, the coprocessor describing
itself; `0x0A`, the byte pipe the application protocol rides in; and `0x0B`,
the transport describing itself. The table is `docs/PROTOCOL.md`'s, from
`shared/x8h7.h`.

**The Arduino sketch on the STM32's M4 goes with them.** The two role columns
above are exclusive, one or the other, never a mixture. In the stock
arrangement both STM32 cores belong to Arduino's ecosystem: the M7 operates
the peripherals on Linux's behalf and ferries the M4's data across the link,
and the M4 runs the sketch. Here both belong to this project, so the cores
change role together.

**That exclusivity is a consequence of choosing Zephyr, not a property of the
board.** A middle arrangement exists: fork Arduino's firmware, keep every
peripheral handler, and add application opcodes beside them, so the M7
bridges and computes at once. It was declined because that firmware's license,
the GNU General Public License (GPL) version 3, would then govern the whole M7
image. Once the M7 is Zephyr instead, nothing answers the vendor's peripheral
identifiers and no Mbed sketch has an inter-core channel to reach, which is
what removes the middle.

## Where the rest is

| File | What it holds |
|---|---|
| `STATUS.md` | what is done and what is not, one row per claim |
| `docs/README.md` | why Zephyr, how the pieces fit, changing the exchange length, and the index of every document and tool |
| `docs/MEASURED.md` | every measurement, dated, with the command that produced it |
| `docs/measured/` | the tables and logs the sweep tools write |
| `docs/LICENSING.md` | where the license boundary falls |

## License

MIT, except `kernel/x8h7/` (GPL-2.0-or-later), which holds patches to the
vendor's Linux kernel modules. See `docs/LICENSING.md`.
