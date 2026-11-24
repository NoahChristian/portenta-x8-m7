# Measured here

Observed on this bench, with the command that produced it. Newest first.

**Captured output is pasted verbatim and never retyped into a table.** A table
is something a person composed; the value of captured output is that nobody
did. Where a number has to be summarized, the capture it came from stays
directly above or below the summary.

**Wrong conclusions stay in this file** as their own dated entries, next to
what they retract. A retraction deleted is a lesson deleted, and the reasoning
that produced a wrong answer is usually still live somewhere else.

Each entry is stamped with the firmware or image version it was taken against,
because a measurement without a version is a measurement of nothing in
particular.

---

## 2026-11-23 — the carrier's boot-select switch has two positions, both off

Read off the hardware. Worth recording because the carrier's datasheet
describes this switch only as "all positions ON" or "all positions OFF" and
never says how many positions there are.

```
BOOT SEL (SW1):  position 1 = OFF
                 position 2 = OFF
```

All off is NORMAL operation mode, which is the setting this project wants, and
it agrees with the board booting its operating system — two independent
observations of the same thing.

Still unread on this carrier: the Ethernet center-tap switch (SW3), which is
the one that decides whether this board has a network at all.

---

## 2026-11-23 — the board definition builds, and the launch check is satisfied

Zephyr 4.5.99, software development kit 1.0.1. **Host-side build results
only — no hardware was involved in anything below.** The board has never been
reachable from this machine; see the open questions at the end.

Both targets configure, compile and link:

```
-- Board: arduino_portenta_x8, qualifiers: stm32h747xx/m4
Memory region         Used Size  Region Size  %age Used
           FLASH:       16144 B         1 MB      1.54%
             RAM:        5632 B       288 KB      1.91%
     SRAM_D2_AXI:           0 B       288 KB      0.00%

-- Board: arduino_portenta_x8, qualifiers: stm32h747xx/m7
           FLASH:       17168 B         1 MB      1.64%
             RAM:        5632 B       512 KB      1.07%
```

### The Cortex-M4 image satisfies the Cortex-M7's launch check

This is the thing worth proving, because failing it produces no symptom at
all. Read out of the linked binary rather than inferred from the build:

```
$ od -A n -t x4 -N 8 build/m4/zephyr/zephyr.bin
 100015c0 08100a25

initial stack pointer : 0x100015C0
reset vector          : 0x08100A25
top byte of SP        : 0x10

M7 check  (sp & 0xFF000000) == 0x10000000  ->  PASS
```

The stack pointer is in the D2 memory seen over AXI, and the reset vector is
in flash bank 2 with the Thumb bit set. Both are what the vendor firmware
requires.

### The guard was proved to fire, not assumed to work

`app/src/main.c` carries a build assertion that turns this silent runtime
failure into a loud compile-time one. A control nobody has seen fire has not
been tested, so the mistake was planted deliberately — an overlay pointing
`zephyr,sram` at `&sram1`, the 0x30000000 alias — and the build refused:

```
error: static assertion failed: "This Cortex-M4 image would be SILENTLY
IGNORED by the Cortex-M7. Its stack must live in the D2 memory seen over AXI
at 0x10000000, not the same memory seen over AHB at 0x30000000. ..."
```

No binary was produced. The overlay was thrown away; it was never part of the
tree.

Both directions therefore shown: the correct configuration builds and
satisfies the check, and the plausible wrong one is refused by name.

---

## 2026-11-23 — repository created, nothing measured yet

Scaffolding only: license boundary, abbreviations glossary and its gate,
documentation skeleton, and the read-only bring-up probe. No hardware has been
touched.

The probe is deliberately read-only. It is run before anything else so that the
board's stock state is on record before this project changes any of it — there
is exactly one chance to capture what the board looked like before, and it is
before.

---

## TBD — not measured, and therefore not known

**Nothing in this section may be cited as evidence.** It exists so that an
unmeasured thing is visible as unmeasured rather than quietly absent. Each row
names what has to be connected or run, and the number that settles it.

### Board identity and stock state

- *Needs:* a Portenta X8 reachable over the Android Debug Bridge.
- *Run:* `python tools/probe.py`
- *Settles:* stock firmware version string, chip unique identifier, kernel
  version, operating-system image version. Everything later is stamped against
  these, so they are captured first.

### Is the i.MX Cortex-M4 reachable on the shipped image?

- *Needs:* the same.
- *Run:* the remote-processor section of `tools/bringup.sh`.
- *Settles:* whether `/sys/class/remoteproc/` exists and is populated, whether
  the kernel carries remote-processor and RPMsg support, and whether a
  reserved-memory carve-out is present in the live device tree.
- *Why it matters:* `HARDWARE_FROM_MANUAL.md` establishes only that the core is
  absent from Arduino's device-tree layer. "Absent from the vendor layer" and
  "unavailable on the image" are different claims and only the board can tell
  them apart. **A negative result is a result** and gets written up here.

### How fast is the inter-chip link, really?

- *Needs:* an echo sketch on the STM32's Cortex-M4 and the board reachable from
  the host.
- *Run:* `python tools/linkbench.py` — not yet written.
- *Settles:* round-trip latency distribution and sustained bytes per second at
  payload sizes up to 1024, which is the per-subframe ceiling.
- *The two targets that matter:* can it sustain roughly 64 kB/s, which is four
  channels at 4 kSPS and four bytes per sample; and can it sustain the
  converter's top rate, roughly 512 kB/s.
- *Why it matters:* the arithmetic ceiling of about 2.5 MB/s is not the binding
  constraint. The link is polled and capped at 1024 bytes per subframe, so
  64 kB/s needs about 64 round trips per second and the top rate needs about
  512. **This measurement decides where the reduction boundary goes** — how
  much the M7 must reduce before anything crosses to Linux — and that decision
  is deliberately not being guessed.

### Does the recovery path actually work?

- *Needs:* the board, and a copy of its own stock STM32 image read back first.
- *Run:* read back the image, then the vendor flashing script, then confirm the
  board returns.
- *Settles:* that a bad Cortex-M7 image is recoverable from Linux with no probe
  and no cable.
- *Why it matters:* this is the property the whole staging plan rests on. **A
  recovery path that has never been run is not a recovery path**, and the time
  to find that out is while the board is still running stock firmware, not
  after the first fork is flashed.

### Which pins can the converter actually use?

- *Needs:* the Portenta Mid Carrier pinout and the STM32H747 AI-package pin
  list.
- *Settles:* SPI, chip select, data-ready and clock pins that exist on the
  112-pin package *and* reach the carrier.
- *Why it matters:* the smaller package has no ports J or K. Pin assignments
  copied from documentation for the 168-pin part will name pins that do not
  exist, and that failure appears at bring-up rather than at compile time.

### Is the core supply configuration right? Settle this before the first Cortex-M7 flash

- *Needs:* the board schematic, or a measurement of the core supply rail.
- *Settles:* whether `power-supply` in the board device tree should stay
  `"ldo"` or become `"smps-ldo"` as on the nearest sibling board.
- *Why it matters more than the other open questions:* Zephyr's own binding
  warns that a value not matching the hardware **deadlocks the part during
  boot and prevents debugging or re-programming**. The conservative value was
  chosen deliberately — see the comment in
  `boards/arduino/portenta_x8/arduino_portenta_x8-common.dtsi` — but
  conservative is not the same as confirmed.
- *Recovery if it is wrong:* better here than on most boards. The application
  processor drives this part's boot-mode pin and its debug lines, so
  system-memory boot and re-flashing are reachable from Linux with no probe.
- *Only affects the Cortex-M7.* The Cortex-M4 does not configure the supply.

### What clock is the Cortex-M4 actually running at?

- *Needs:* the board, or the vendor firmware's clock configuration.
- *Settles:* whether `clock-frequency` on the Cortex-M4 target should be the
  240 MHz currently declared.
- *Why it matters:* nothing fails outright if this is wrong. Every delay,
  timeout and baud rate is simply wrong by the same ratio, which is a far
  worse way to find out.

### Are the console pins reachable on this carrier?

- *Needs:* the carrier pinout.
- *Settles:* whether `usart1` on PA9/PA10 comes out anywhere. It is declared
  but **disabled**, and no console is configured, because an image blocking on
  a port nobody reads is indistinguishable from one that crashed.
- *Note:* the sibling board's console pins cannot be copied — its "UART0" uses
  PI9, and port I does not exist on this package.

### Converter board

- *Needs:* a second ADS131M04 board built up. Three exist; one is populated and
  in use elsewhere.
- *Why it is listed here:* it is off the critical path on purpose. The link
  measurement and the protocol work run against a synthetic source behind the
  acquisition seam, so this build proceeds in parallel rather than blocking.
