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

### Converter board

- *Needs:* a second ADS131M04 board built up. Three exist; one is populated and
  in use elsewhere.
- *Why it is listed here:* it is off the critical path on purpose. The link
  measurement and the protocol work run against a synthetic source behind the
  acquisition seam, so this build proceeds in parallel rather than blocking.
