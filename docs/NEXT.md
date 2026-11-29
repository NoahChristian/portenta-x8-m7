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

### The link measurement

Latency distribution and sustained bytes per second through the byte pipe, at
payload sizes up to 1024. **This is the measurement the whole design defers
to** - it decides where the reduction boundary sits - and it only became
possible when the link started working.

Two things already known constrain it and should be stated in the result
rather than discovered again:

- the coprocessor can only **request** a transfer, not send one, so block
  latency includes however long the host takes to notice
- a reply arrives about **346 ms** after its request, which is the cadence any
  throughput figure will be a multiple of

### The second converter board

Off the critical path by design, with its own lead time. Stages 1 and 2 run
against a synthetic source behind the acquisition seam.

## Defects located and not fixed

### The stale-reply pattern in the other peripherals

`rtc`, `gpio`, `pwm` and `adc` each wait for "a packet arrived" and then check
whether it was theirs, which is the shape that was fixed in the coprocessor's
own peripheral. Each has its own reply slot, so they cannot contaminate each
other - but each can contaminate itself across its own opcodes, and the clock
has more than one.

None is known to misbehave. The shape is there.

### A read that reports success after an invalid response

```c
  } else {
    DBG_ERROR("Invalid response\n");
  }
  return 0;
```

`x8h7_rtc_read_time` returns success after an invalid response, leaving the
caller's time structure untouched - so whatever that structure held is
reported as the time. It turns a link failure into a plausible wrong answer,
which is the worst available outcome for a clock.

### The weekday the host sends is out of range

The host sends the weekday as Linux numbers it, where Sunday is 0. This chip
defines 1 through 7 and nothing checks the range, because `USE_FULL_ASSERT`
is commented out. Every Sunday the date write carries an undefined weekday.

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
