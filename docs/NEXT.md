# What is left

Why this file exists: the list of open work had only ever been said out loud,
which means it survived exactly as long as the conversation it was said in.
Everything here is either a measurement that has not been taken or a defect
that has been located and not fixed. Anything already settled is in
`MEASURED.md` and does not appear again here.

Each item says what it is blocked on, because the blocking is the part that
gets forgotten and then rediscovered.

## Instrumentation that other work is waiting on

### A persistent store, so a reset leaves a record

**The one that unblocks the most.** `pstore` is mounted and has **no backing
region**: zero `ramoops` nodes in the device tree, so a reset keeps nothing.

That is why the light sleep state's reset is undiagnosed - it restarts the
board and destroys its own evidence, and the first attempt at it wrote a log
to `/var/log`, which is a tmpfs here, so the reboot deleted the record of
itself.

- **What it needs:** a reserved-memory node for `ramoops` in the device tree,
  which means an image rebuild. The device tree source is in the build host's
  kernel tree and the image build is now a known quantity.
- **What it would then answer:** why writing `freeze` to the sleep control
  resets the board; any kernel oops that takes the board down before the log
  reaches disk; and the coprocessor driver's own faults across a reset.
- **Worth doing before** any further sleep work, because without it every
  attempt costs a reboot and yields nothing.

### Coprocessor firmware instrumentation

The clock fault is narrowed to a stale payload being acted on, and where the
substitution happens is not established. The instrument is a memory buffer
the handler writes and the debug port reads - `printf` goes to a serial port
this carrier does not bring out, and sending it over the inter-chip link would
mean diagnosing the link over the link.

- **Ready:** the toolchain is installed, the firmware builds, the flash path
  needs no downtime, and the vendor image is on the board to return to.
- **Checked:** the current source still does one fixed 256-byte exchange, so
  flashing it will not break the pairing that makes the link work.

## Stage 1, which is the project's own first milestone

### The throughput half of the measurement

**Now the item the design question turns on.** The cadence is measured and the
answer makes this urgent rather than optional:

```
usable payload in one exchange     248 bytes
round trips a second, measured    1045      so request-reply gives 259 kB/s
four channels at 4 kSPS            64 kB/s  a quarter of that - comfortable
the converter's top rate          512 kB/s  twice that - NOT reachable this way
the wire ceiling at 20 MHz        2.4 MB/s  so only 11% of the wire is in use
```

The measured figure is a **synchronous round trip**: one request out, one
answer back, one at a time. Streaming does not work that way, and whether the
per-exchange overhead can be amortized across a fuller frame is exactly what
has not been tested. The wire being 89% idle says there is headroom to look
for; it does not say the overhead will amortize.

- **What it needs:** something that echoes on the byte pipe, which means an
  application on the coprocessor's second core - and that core's flash bank
  reads erased, so there is none. That makes this wait on Stage 1.5.
- **What it would decide:** whether the converter's top rate is reachable at
  all over this link, and therefore where the reduction boundary goes. That is
  the question the whole plan defers to.

### Close the remaining factor of 2.3

```
2026-11-23  vendor image, kernel 5.10.93, no patches     302.5 us   2380 /s
2026-11-29  our image, kernel 6.1.24 real-time, patched  913.8 us   1045 /s
```

Both measured on the board by the same script, so the host transport is in
neither number. The candidates are the kernel version, the real-time
scheduling model, and our five patches; nothing so far separates them.

**Lower priority than it looks.** The thousandfold regression is closed, this
is a factor of two, and the throughput question above could make it irrelevant
either way. Worth a look when something else needs a kernel rebuild anyway.

### The second converter board

Off the critical path by design, with its own lead time. Stages 1 and 2 run
against a synthetic source behind the acquisition seam.

## Defects located and not fixed

### The analog peripheral reports a timed-out read as a reading of -110

**Found 2026-11-29 by counting, not by reading, and it should be fixed next
time these modules are built.** From `x8h7_adc.c`:

```c
*val = x8h7_adc_read_chan(adc, chan->channel);
mutex_unlock(&adc->lock);
if (*val == -1) {
  return -EIO;
```

`x8h7_adc_read_chan` returns `-ETIMEDOUT`, which is **-110, not -1**, so the
test misses and the read succeeds carrying -110 where a sample should be.

- **Measured:** 345 receive timeouts on a wedged link, every one of them
  reported to the reading program as a successful read of -110. Nothing
  raised an error.
- **Why it matters beyond tidiness:** this is the instrument Stage 1's
  cadence is measured with, so a run against a wedged link produces a full
  set of plausible-looking timings and no complaint. The 2000-sample capture
  would still be written.
- **The fix is the error path, not the opcode check:** compare against the
  real return value, or have the reader return the error separately from the
  value. Both of this driver's other readers were given the same treatment in
  patch 0004.
- **Check `pwm` in the same pass** - same family, same shape, not yet read.

### The pulse and analog peripherals' opcode check

A different defect from the one above, in the same two files. `pwm` and `adc`
share the wait-then-check shape that was fixed in the clock, the input
expander and the coprocessor's own peripheral. They are left alone on purpose:
**neither checks an opcode at all**, so there is nothing to discriminate and a
stale reply carries the same kind of answer, one sample old at worst.

Worth keeping the two apart, because the reason for leaving this one alone
does not extend to the one above: **not checking an opcode makes a stale reply
harmless; not checking the error value makes a missing reply invisible.**

Recorded so the shape is not rediscovered and mistaken for an oversight. If
either ever grows a second request type, it acquires the defect at that
moment.

### The dump wedges the link, so a diagnostic session needs a resync after it

Not a defect to fix - a property to know before using the instrument. Running
with `pkt_debug` set leaves the link timing out on every read, and it does not
recover on its own. `x8h7-resync` brings it back in one attempt with no
reboot. Measured, both the wedge and the recovery.

### Tidying on the board

The superseded modules from two earlier builds are still parked on the running
bank, and the state bundle has not been re-captured since the configuration
changed.

## Blocked on something outside this project

### Sleeping

The deep state is refused by the secure firmware with `PSCI_RET_DENIED`; the
light state resets the board. The wake-source change in the driver is correct
and has nothing to demonstrate until one of those changes.

- the deep state's refusal is the firmware's decision, not Linux's
- the light state's reset needs the persistent store above before it is worth
  another attempt

### The coprocessor's own console

Not brought out on this carrier. Wanted for firmware work, and the memory
buffer instrument above is the way around it.
