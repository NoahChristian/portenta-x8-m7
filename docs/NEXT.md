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

### Turn off the per-transfer log dump and re-measure

**The most valuable item in this file, and it should be quick.** The link
sustained **2380 round trips a second** on 2026-11-23 and sustains **3** on
our stack - about a thousandfold regression that we introduced.

The driver is dumping both 256-byte buffers to the kernel log on every single
exchange: 512 formatting calls and two log lines of some 800 characters, per
transfer. That is the leading explanation and it fits the tight single-mode
distribution, the absence of any timer in the driver, and the reply collected
one cycle late.

- **What to find first:** where the flag enabling that dump is set. It is not
  in the recipe, the module's Makefile, any of the four patches, or the module
  class, and the compile log that would settle it is deleted by `rm_work`.
  Build with `rm_work` disabled for this recipe, or print the flags from the
  Makefile, and the answer falls out.
- **Then:** rebuild without it and run `tools/linkbench.py` again. If the
  cadence returns to thousands per second, the regression is closed and Stage
  1 has a number that can be designed against.
- **Keep the dump available.** Every link diagnosis this week was read out of
  it, so the aim is to make it switchable rather than to delete it.
- **Already ruled out:** host-side timers, and processor throttling - the die
  went 73 to 74 C and did not throttle at any sample point.

### Reproduce the fast figure on a build we can rebuild

The 2380-per-second measurement was taken on the vendor image over the debug
bridge, which is not an image this project can reproduce. **A number measured
once, on something nobody can rebuild, is not a foundation** - so it needs
reproducing on our own image before the acquisition design leans on it.

### The throughput half of the measurement

The cadence is measured; bytes per second at payload sizes up to 1024 is not.
It needs something that echoes on the byte pipe, which means an application on
the coprocessor's second core - and that core's flash bank reads erased, so
there is none.

Worth doing only after the pacing question above, because a throughput figure
taken at three exchanges a second measures the pace again rather than the
payload.

### The second converter board

Off the critical path by design, with its own lead time. Stages 1 and 2 run
against a synthetic source behind the acquisition seam.

## Defects located and not fixed

### The pulse and analog peripherals' wait

`pwm` and `adc` share the wait-then-check shape that was fixed in the clock,
the input expander and the coprocessor's own peripheral. They are left alone
on purpose: **neither checks an opcode at all**, so there is nothing to
discriminate and a stale reply carries the same kind of answer, one sample old
at worst.

Recorded so the shape is not rediscovered and mistaken for an oversight. If
either ever grows a second request type, it acquires the defect at that
moment.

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
